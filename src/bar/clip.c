/* Clipboard history (Super+V), native: xde-bar watches the selection through
 * ext-data-control-v1, keeps texts and PNG images, and shows a popup to paste
 * an older entry. Picking one makes it the selection again and asks the
 * compositor (xde-shot socket, "paste") to type Ctrl+V into the window.
 * xde.conf: clip_history 1|0, clip_max N, clip_images 1|0, clip_persist 1|0.
 * Password managers' copies (x-kde-passwordManagerHint) are never stored.
 * Idle cost: nothing until something is copied (one pipe read per copy). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <png.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include "shell.h"
#include "clip.h"
#include "ext-data-control-v1-client-protocol.h"

#define MAXITEM 200
#define CW 380
#define CHMAX 540
#define HEAD 52
#define TROW 64
#define IROW 132
#define TEXT_MAX (4u << 20)
#define IMG_MAX (48u << 20)

struct item { bool image, pinned; char *data; size_t len; uint32_t *thumb; int tw, th; char *preview; };
struct offer { bool png, text, secret; char text_mime[48]; };

static struct {
	struct ext_data_control_manager_v1 *mgr;
	struct ext_data_control_device_v1 *dev;
	struct item it[MAXITEM];
	int n;
	bool enabled, images, persist;
	int max;
	/* selection being read */
	int rfd;
	char *rbuf;
	size_t rlen, rcap, rmax;
	bool rimage;
	/* our own selection when an entry is pasted */
	struct ext_data_control_source_v1 *src;
	char *sdata;
	size_t slen;
	bool simage;
	/* popup */
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct buf bufs[2];
	bool configured;
	int h, hover, sel, scroll, press;
	double mx, my;
} c = { .rfd = -1, .hover = -1, .sel = 0, .press = -1, .max = 25 };

/* ---------- storage ---------- */

static void item_free(struct item *x) {
	free(x->data); free(x->thumb); free(x->preview);
	memset(x, 0, sizeof(*x));
}
static void remove_at(int i) {
	item_free(&c.it[i]);
	memmove(&c.it[i], &c.it[i + 1], (c.n - i - 1) * sizeof(*c.it));
	c.n--;
	memset(&c.it[c.n], 0, sizeof(*c.it));
}
static void trim(void) {
	for (int i = c.n - 1; i >= 0 && c.n > c.max; i--) if (!c.it[i].pinned) remove_at(i);
}
static void store_dir(char *out, size_t n) {
	const char *dh = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	if (dh && *dh) snprintf(out, n, "%s/xplora-de/clipboard", dh);
	else snprintf(out, n, "%s/.local/share/xplora-de/clipboard", home ? home : "/tmp");
}
static uint64_t fnv(const char *p, size_t n) {
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < n; i++) { h ^= (unsigned char)p[i]; h *= 1099511628211ull; }
	return h;
}
static void wipe_dir(const char *dir, bool all, char keep[][40], int nkeep) {
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *e;
	char p[700];
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		bool k = false;
		for (int i = 0; !all && i < nkeep; i++) if (!strcmp(keep[i], e->d_name)) k = true;
		if (k || !strcmp(e->d_name, "index")) continue;
		snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
		unlink(p);
	}
	closedir(d);
	if (all) { snprintf(p, sizeof(p), "%s/index", dir); unlink(p); }
}
/* content addressed files + an index; unchanged entries are never rewritten */
static void save(void) {
	char dir[600], p[700];
	store_dir(dir, sizeof(dir));
	if (!c.persist) return;
	char tmp[620];
	snprintf(tmp, sizeof(tmp), "%s", dir);
	for (char *s = tmp + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(tmp, 0700); *s = '/'; }
	mkdir(dir, 0700);
	static char names[MAXITEM][40];
	for (int i = 0; i < c.n; i++) {
		struct item *x = &c.it[i];
		snprintf(names[i], 40, "%016llx.%s", (unsigned long long)fnv(x->data, x->len), x->image ? "png" : "txt");
		snprintf(p, sizeof(p), "%s/%s", dir, names[i]);
		if (access(p, F_OK) == 0) continue;
		int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (fd < 0) continue;
		size_t off = 0;
		while (off < x->len) { ssize_t w = write(fd, x->data + off, x->len - off); if (w <= 0) break; off += w; }
		close(fd);
	}
	snprintf(p, sizeof(p), "%s/index", dir);
	FILE *f = fopen(p, "w");
	if (f) {
		for (int i = 0; i < c.n; i++) fprintf(f, "%d %s\n", c.it[i].pinned, names[i]);
		fclose(f);
	}
	wipe_dir(dir, false, names, c.n);
}

/* ---------- entries ---------- */

/* thumbnail: fit in tw x th, premultiplied ARGB */
static bool decode_png(struct item *x) {
	png_image img = { .version = PNG_IMAGE_VERSION };
	if (!png_image_begin_read_from_memory(&img, x->data, x->len)) return false;
	if (img.width == 0 || img.height == 0 || (uint64_t)img.width * img.height > 8192ull * 8192) {
		png_image_free(&img);
		return false;
	}
	img.format = PNG_FORMAT_BGRA;
	uint32_t *px = malloc(PNG_IMAGE_SIZE(img));
	if (!px || !png_image_finish_read(&img, NULL, px, 0, NULL)) { free(px); png_image_free(&img); return false; }
	int W = img.width, H = img.height, mw = CW - 40, mh = IROW - 20;
	double k = (double)mw / W < (double)mh / H ? (double)mw / W : (double)mh / H;
	if (k > 1) k = 1;
	x->tw = W * k < 1 ? 1 : (int)(W * k);
	x->th = H * k < 1 ? 1 : (int)(H * k);
	x->thumb = malloc((size_t)x->tw * x->th * 4);
	for (int j = 0; x->thumb && j < x->th; j++)
		for (int i = 0; i < x->tw; i++) {
			uint32_t s = px[(int)(j / k) * W + (int)(i / k)];
			uint32_t a = s >> 24;
			uint32_t r = ((s >> 16) & 255) * a / 255, g = ((s >> 8) & 255) * a / 255, bl = (s & 255) * a / 255;
			x->thumb[j * x->tw + i] = a << 24 | r << 16 | g << 8 | bl;
		}
	free(px);
	return x->thumb != NULL;
}
static char *make_preview(const char *s, size_t n) {
	size_t cap = n < 600 ? n : 600;
	char *o = malloc(cap + 1), *w = o;
	bool sp = true;
	for (size_t i = 0; i < n && (size_t)(w - o) < cap; i++) {
		unsigned char ch = s[i];
		if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') { if (!sp) *w++ = ' '; sp = true; continue; }
		if (ch < 0x20 || ch == 0x7f) continue;
		*w++ = ch;
		sp = false;
	}
	while (w > o && w[-1] == ' ') w--;
	/* never end inside a UTF-8 sequence */
	while (w > o && ((unsigned char)w[-1] & 0xc0) == 0x80) w--;
	if (w > o && ((unsigned char)w[-1] & 0xc0) == 0xc0) w--;
	*w = 0;
	return o;
}
static void ingest(char *data, size_t len, bool image) {
	if (!len) { free(data); return; }
	for (int i = 0; i < c.n; i++) {
		struct item *x = &c.it[i];
		if (x->image == image && x->len == len && !memcmp(x->data, data, len)) {
			free(data);
			if (i == 0) return;
			struct item keep = *x;
			memmove(&c.it[1], &c.it[0], i * sizeof(*c.it));
			c.it[0] = keep;
			save();
			clip_redraw();
			return;
		}
	}
	struct item x = { .image = image, .data = data, .len = len };
	if (image && !decode_png(&x)) { item_free(&x); return; }
	if (!image) {
		x.preview = make_preview(data, len);
		if (!x.preview[0]) { item_free(&x); return; }
	}
	if (c.n == MAXITEM) remove_at(c.n - 1);
	memmove(&c.it[1], &c.it[0], c.n * sizeof(*c.it));
	c.it[0] = x;
	c.n++;
	trim();
	save();
	clip_redraw();
}

static void load(void) {
	char dir[600], p[700], line[128];
	store_dir(dir, sizeof(dir));
	snprintf(p, sizeof(p), "%s/index", dir);
	FILE *f = fopen(p, "r");
	if (!f) return;
	char names[MAXITEM][40];
	int pins[MAXITEM], n = 0;
	while (n < MAXITEM && fgets(line, sizeof(line), f))
		if (sscanf(line, "%d %39s", &pins[n], names[n]) == 2) n++;
	fclose(f);
	/* oldest first so ingest leaves the newest on top */
	for (int i = n - 1; i >= 0; i--) {
		snprintf(p, sizeof(p), "%s/%s", dir, names[i]);
		FILE *d = fopen(p, "rb");
		if (!d) continue;
		fseek(d, 0, SEEK_END);
		long sz = ftell(d);
		fseek(d, 0, SEEK_SET);
		char *buf = sz > 0 && sz < (long)IMG_MAX ? malloc(sz) : NULL;
		if (buf && fread(buf, 1, sz, d) == (size_t)sz) {
			bool img = strstr(names[i], ".png") != NULL;
			bool was = c.persist;
			c.persist = false; /* no rewrite while loading */
			ingest(buf, sz, img);
			c.persist = was;
			if (c.n && pins[i]) c.it[0].pinned = true;
		} else free(buf);
		fclose(d);
	}
}

void clip_reload(void) {
	char v[32];
	themefile_conf_get(b.conf, "clip_history", v, sizeof(v), "1");
	c.enabled = atoi(v) != 0;
	themefile_conf_get(b.conf, "clip_images", v, sizeof(v), "1");
	c.images = atoi(v) != 0;
	themefile_conf_get(b.conf, "clip_max", v, sizeof(v), "25");
	c.max = atoi(v);
	if (c.max < 5) c.max = 5;
	if (c.max > MAXITEM) c.max = MAXITEM;
	themefile_conf_get(b.conf, "clip_persist", v, sizeof(v), "0");
	bool persist = atoi(v) != 0;
	char dir[600];
	store_dir(dir, sizeof(dir));
	if (!persist) wipe_dir(dir, true, NULL, 0);
	bool was = c.persist;
	c.persist = persist;
	if (!c.enabled) while (c.n) remove_at(0);
	if (!c.images) for (int i = c.n - 1; i >= 0; i--) if (c.it[i].image) remove_at(i);
	trim();
	if (persist && !was && c.dev) save();
	clip_redraw();
}

/* ---------- data control ---------- */

static void offer_mime(void *d, struct ext_data_control_offer_v1 *o, const char *mime) {
	struct offer *of = d;
	if (!strcmp(mime, "image/png")) of->png = true;
	else if (!strcmp(mime, "x-kde-passwordManagerHint")) of->secret = true;
	else if (!strcmp(mime, "text/plain;charset=utf-8") || ((!strcmp(mime, "UTF8_STRING") ||
			!strcmp(mime, "text/plain") || !strcmp(mime, "STRING")) && !of->text)) {
		of->text = true;
		snprintf(of->text_mime, sizeof(of->text_mime), "%s", mime);
	}
}
static const struct ext_data_control_offer_v1_listener offer_l = { .offer = offer_mime };

static void read_abort(void) {
	if (c.rfd >= 0) close(c.rfd);
	c.rfd = -1;
	free(c.rbuf);
	c.rbuf = NULL;
	c.rlen = c.rcap = 0;
}
static void dev_data_offer(void *d, struct ext_data_control_device_v1 *dev, struct ext_data_control_offer_v1 *o) {
	ext_data_control_offer_v1_add_listener(o, &offer_l, calloc(1, sizeof(struct offer)));
}
static void drop_offer(struct ext_data_control_offer_v1 *o) {
	if (!o) return;
	free(ext_data_control_offer_v1_get_user_data(o));
	ext_data_control_offer_v1_destroy(o);
}
static void dev_selection(void *d, struct ext_data_control_device_v1 *dev, struct ext_data_control_offer_v1 *o) {
	if (!o) return;
	struct offer *of = ext_data_control_offer_v1_get_user_data(o);
	bool image = c.images && of->png;
	if (c.enabled && !of->secret && (image || of->text)) {
		read_abort();
		int p[2];
		if (pipe2(p, O_CLOEXEC) == 0) {
			ext_data_control_offer_v1_receive(o, image ? "image/png" : of->text_mime, p[1]);
			close(p[1]);
			fcntl(p[0], F_SETFL, O_NONBLOCK);
			c.rfd = p[0];
			c.rimage = image;
			c.rmax = image ? IMG_MAX : TEXT_MAX;
		}
	}
	drop_offer(o);
	wl_display_flush(b.dpy);
}
static void dev_finished(void *d, struct ext_data_control_device_v1 *dev) {
	ext_data_control_device_v1_destroy(dev);
	c.dev = NULL;
}
static void dev_primary(void *d, struct ext_data_control_device_v1 *dev, struct ext_data_control_offer_v1 *o) {
	drop_offer(o);
}
static const struct ext_data_control_device_v1_listener dev_l = {
	.data_offer = dev_data_offer, .selection = dev_selection, .finished = dev_finished,
	.primary_selection = dev_primary,
};

void clip_bind(struct wl_registry *r, uint32_t name, uint32_t ver) {
	c.mgr = wl_registry_bind(r, name, &ext_data_control_manager_v1_interface, 1);
}
void clip_init(void) {
	clip_reload(); /* c.dev is still NULL: nothing is written before load() */
	if (c.persist) load();
	if (!c.mgr || !b.seat) return;
	c.dev = ext_data_control_manager_v1_get_data_device(c.mgr, b.seat);
	ext_data_control_device_v1_add_listener(c.dev, &dev_l, NULL);
}

void clip_pollfd(struct pollfd *p) {
	*p = (struct pollfd){ .fd = c.rfd, .events = POLLIN };
}
void clip_dispatch(struct pollfd *p) {
	if (c.rfd < 0 || !(p->revents & (POLLIN | POLLHUP | POLLERR))) return;
	for (;;) {
		if (c.rlen + 65536 > c.rcap) {
			size_t nc = c.rcap ? c.rcap * 2 : 65536 * 2;
			char *nb = realloc(c.rbuf, nc);
			if (!nb) { read_abort(); return; }
			c.rbuf = nb;
			c.rcap = nc;
		}
		ssize_t n = read(c.rfd, c.rbuf + c.rlen, c.rcap - c.rlen);
		if (n > 0) {
			c.rlen += n;
			if (c.rlen > c.rmax) { read_abort(); return; }
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
		break; /* EOF or error */
	}
	char *data = c.rbuf;
	size_t len = c.rlen;
	bool image = c.rimage;
	close(c.rfd);
	c.rfd = -1;
	c.rbuf = NULL;
	c.rlen = c.rcap = 0;
	ingest(data, len, image);
}

/* ---------- paste ---------- */

static void src_send(void *d, struct ext_data_control_source_v1 *s, const char *mime, int32_t fd) {
	/* a slow reader must never stall the bar: a grandchild writes */
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() == 0) {
			size_t off = 0;
			while (off < c.slen) { ssize_t w = write(fd, c.sdata + off, c.slen - off); if (w <= 0) break; off += w; }
			_exit(0);
		}
		_exit(0);
	}
	close(fd);
	if (pid > 0) waitpid(pid, NULL, 0);
}
static void src_cancelled(void *d, struct ext_data_control_source_v1 *s) {
	ext_data_control_source_v1_destroy(s);
	if (s == c.src) { c.src = NULL; free(c.sdata); c.sdata = NULL; c.slen = 0; }
}
static const struct ext_data_control_source_v1_listener src_l = { .send = src_send, .cancelled = src_cancelled };

static void ask_paste(void) {
	const char *rt = getenv("XDG_RUNTIME_DIR"), *wd = getenv("WAYLAND_DISPLAY");
	if (!rt || !wd) return;
	const char *base = strrchr(wd, '/');
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "%s/xde-shot-%s.sock", rt, base ? base + 1 : wd);
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) return;
	if (connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0 && write(fd, "paste\n", 6) < 0) {}
	close(fd);
}

static void pick(int i) {
	if (i < 0 || i >= c.n || !c.mgr || !c.dev) return;
	struct item x = c.it[i];
	if (i) { memmove(&c.it[1], &c.it[0], i * sizeof(*c.it)); c.it[0] = x; save(); }
	if (c.src) { ext_data_control_source_v1_destroy(c.src); c.src = NULL; free(c.sdata); }
	c.sdata = malloc(x.len);
	if (!c.sdata) return;
	memcpy(c.sdata, x.data, x.len);
	c.slen = x.len;
	c.simage = x.image;
	c.src = ext_data_control_manager_v1_create_data_source(c.mgr);
	ext_data_control_source_v1_add_listener(c.src, &src_l, NULL);
	if (x.image) ext_data_control_source_v1_offer(c.src, "image/png");
	else {
		static const char *m[] = { "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT" };
		for (int k = 0; k < 5; k++) ext_data_control_source_v1_offer(c.src, m[k]);
	}
	ext_data_control_device_v1_set_selection(c.dev, c.src);
	clip_close();
	wl_display_flush(b.dpy);
	ask_paste();
}

/* ---------- popup ---------- */

static int row_h(int i) { return c.it[i].image ? IROW : TROW; }
static int content_h(void) {
	int h = 0;
	for (int i = 0; i < c.n; i++) h += row_h(i) + 4;
	return h;
}
static int popup_h(void) {
	int h = HEAD + (c.n && c.enabled ? content_h() : 72) + 8;
	return h > CHMAX ? CHMAX : h;
}
static int row_y(int i) {
	int y = HEAD - c.scroll;
	for (int k = 0; k < i; k++) y += row_h(k) + 4;
	return y;
}
enum { HIT_CLEAR = -10, HIT_DEL = 2000, HIT_PIN = 3000 };
static int chit(double x, double y) {
	if (y < HEAD) return x >= CW - 104 && x < CW - 12 && y >= 12 && y < 40 && c.n ? HIT_CLEAR : -1;
	for (int i = 0; i < c.n; i++) {
		int ry = row_y(i), rh = row_h(i);
		if (y < ry || y >= ry + rh || x < 8 || x >= CW - 8) continue;
		if (x >= CW - 44 && y < ry + 34) return HIT_DEL + i;
		if (x >= CW - 76 && x < CW - 44 && y < ry + 34) return HIT_PIN + i;
		return i;
	}
	return -1;
}

/* text that fits in w, cut at a UTF-8 boundary */
static int fit(const char *s, int w) {
	int n = (int)strlen(s), lo = 0;
	char tmp[700];
	for (int k = 0; k < n; ) {
		int step = 1;
		while (k + step < n && ((unsigned char)s[k + step] & 0xc0) == 0x80) step++;
		int nk = k + step;
		if (nk >= (int)sizeof(tmp)) break;
		memcpy(tmp, s, nk);
		tmp[nk] = 0;
		if (paint_text_width(b.font, tmp) > w) break;
		lo = k = nk;
	}
	return lo;
}
static void glyph_pin(struct canvas *cv, int x, int y, bool on, uint32_t fg) {
	paint_rrect(cv, x + 4, y, 8, 9, 2, fg);
	if (!on) paint_rrect(cv, x + 5, y + 1, 6, 7, 1.5f, b.theme.menu_bg);
	paint_line(cv, x + 2, y + 9, x + 14, y + 9, 1.4f, fg);
	paint_line(cv, x + 8, y + 9, x + 8, y + 16, 1.4f, fg);
}

static void cdraw(void) {
	if (!c.surf || !c.configured) return;
	struct buf *x = shm_buf(c.bufs, CW, c.h);
	if (!x) return;
	struct canvas cv = { x->px, CW, c.h };
	const struct xde_theme *t = &b.theme;
	memset(x->px, 0, x->size);
	paint_rrect(&cv, 0, 0, CW, c.h, 8, t->menu_border);
	paint_rrect(&cv, 1, 1, CW - 2, c.h - 2, 7, t->menu_bg);
	int asc = b.font ? b.font->ascent : 10;
	if (!c.enabled || !c.n) {
		paint_text(&cv, b.font_big, "Clipboard", 16, 32, CW, t->bar_fg);
		const char *msg = !c.enabled ? "History is off. Turn it on in Settings > Clipboard." : "Nothing copied yet.";
		paint_text(&cv, b.font, msg, 16, HEAD + 34, CW - 16, t->bar_fg2);
		goto commit;
	}
	struct canvas body = cv;
	for (int i = 0; i < c.n; i++) {
		int ry = row_y(i), rh = row_h(i);
		if (ry + rh < HEAD || ry > c.h) continue;
		struct item *it = &c.it[i];
		/* rows scroll under the header: draw into the area below it only */
		uint32_t bg = (c.hover == i || c.hover == HIT_DEL + i || c.hover == HIT_PIN + i || c.sel == i) ? t->menu_sel : t->menu_field;
		int top = ry < HEAD ? HEAD : ry, bot = ry + rh > c.h - 4 ? c.h - 4 : ry + rh;
		if (bot <= top) continue;
		body.px = cv.px + top * CW;
		body.h = bot - top;
		int oy = ry - top;
		paint_rrect(&body, 8, oy, CW - 16, rh, 6, bg);
		if (it->image) {
			int ix = (CW - it->tw) / 2, iy = oy + (rh - it->th) / 2;
			for (int j = 0; j < it->th; j++) {
				if (iy + j < 0 || iy + j >= body.h) continue;
				for (int k = 0; k < it->tw; k++) {
					uint32_t *dst = &body.px[(iy + j) * CW + ix + k];
					*dst = over(it->thumb[j * it->tw + k], *dst);
				}
			}
		} else {
			const char *s = it->preview;
			int w = CW - 16 - 16 - 80;
			int n1 = fit(s, w);
			char l1[700];
			snprintf(l1, sizeof(l1), "%.*s", n1, s);
			paint_text(&body, b.font, l1, 20, oy + 22 + asc / 2, CW - 96, t->bar_fg);
			if (s[n1]) {
				const char *r = s + n1;
				while (*r == ' ') r++;
				int n2 = fit(r, CW - 40);
				char l2[700];
				snprintf(l2, sizeof(l2), "%.*s%s", n2, r, r[n2] ? "..." : "");
				paint_text(&body, b.font, l2, 20, oy + 42 + asc / 2, CW - 16, t->bar_fg2);
			}
		}
		bool hot = c.hover == i || c.hover == HIT_DEL + i || c.hover == HIT_PIN + i || c.sel == i;
		if (hot || it->pinned) {
			uint32_t fg = it->pinned ? t->accent : t->bar_fg2;
			if (c.hover == HIT_PIN + i) paint_rrect(&body, CW - 76, oy + 6, 28, 28, 4, t->bar_hover);
			glyph_pin(&body, CW - 70, oy + 12, it->pinned, fg);
		}
		if (hot) {
			if (c.hover == HIT_DEL + i) paint_rrect(&body, CW - 44, oy + 6, 28, 28, 4, t->bar_hover);
			paint_line(&body, CW - 35, oy + 15, CW - 25, oy + 25, 1.3f, t->bar_fg);
			paint_line(&body, CW - 35, oy + 25, CW - 25, oy + 15, 1.3f, t->bar_fg);
		}
	}
	/* header on top of anything scrolled under it */
	paint_fill(&cv, 1, 8, CW - 2, HEAD - 8, premul(t->menu_bg, 1));
	paint_rrect(&cv, 1, 1, CW - 2, 14, 7, t->menu_bg);
	paint_text(&cv, b.font_big, "Clipboard", 16, 32, CW, t->bar_fg);
	if (c.hover == HIT_CLEAR) paint_rrect(&cv, CW - 104, 12, 92, 28, 4, t->bar_hover);
	paint_text(&cv, b.font, "Clear all", CW - 104 + (92 - paint_text_width(b.font, "Clear all")) / 2, 26 + asc / 2,
		CW, t->bar_fg);
commit:
	wl_surface_attach(c.surf, x->wl, 0, 0);
	wl_surface_damage_buffer(c.surf, 0, 0, CW, c.h);
	wl_surface_commit(c.surf);
	x->busy = true;
}

static void cls_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	c.configured = true;
	cdraw();
}
static void cls_closed(void *d, struct zwlr_layer_surface_v1 *ls) { clip_close(); }
static const struct zwlr_layer_surface_v1_listener cls_l = { cls_configure, cls_closed };

bool clip_open(void) { return c.surf != NULL; }
bool clip_owns(struct wl_surface *s) { return s && s == c.surf; }

static void clamp_scroll(void) {
	int max = HEAD + content_h() + 8 - c.h;
	if (c.scroll > max) c.scroll = max;
	if (c.scroll < 0) c.scroll = 0;
}
static void resize(void) {
	int h = popup_h();
	clamp_scroll();
	if (h == c.h) { cdraw(); return; }
	c.h = h;
	zwlr_layer_surface_v1_set_size(c.ls, CW, h);
	wl_surface_commit(c.surf);
}
void clip_redraw(void) {
	if (!c.surf) return;
	if (c.sel >= c.n) c.sel = c.n - 1;
	if (c.sel < 0) c.sel = 0;
	resize();
}

void clip_close(void) {
	if (!c.surf) return;
	if (b.ptr_surf == c.surf) b.ptr_surf = NULL;
	zwlr_layer_surface_v1_destroy(c.ls);
	wl_surface_destroy(c.surf);
	shm_bufs_free(c.bufs);
	c.surf = NULL; c.ls = NULL; c.configured = false;
	c.hover = c.press = -1;
}
void clip_toggle(void) {
	if (c.surf) { clip_close(); return; }
	c.sel = 0; c.scroll = 0; c.hover = -1;
	c.h = popup_h();
	c.surf = wl_compositor_create_surface(b.comp);
	c.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, c.surf, b.active_output,
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "xde-clipboard");
	zwlr_layer_surface_v1_add_listener(c.ls, &cls_l, NULL);
	zwlr_layer_surface_v1_set_size(c.ls, CW, c.h);
	static const uint32_t edge[] = { ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT };
	zwlr_layer_surface_v1_set_anchor(c.ls, edge[bar_pos]);
	bar_margin(c.ls, 12, 12, 12, 12);
	zwlr_layer_surface_v1_set_keyboard_interactivity(c.ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	wl_surface_commit(c.surf);
}

void clip_motion(double x, double y) {
	c.mx = x; c.my = y;
	int h = chit(x, y);
	if (h != c.hover) { c.hover = h; cdraw(); }
}
void clip_leave(void) { if (c.hover != -1) { c.hover = -1; cdraw(); } }
/* Clear all: pinned items stay, like Windows */
void clip_clear(void) {
	for (int i = c.n - 1; i >= 0; i--) if (!c.it[i].pinned) remove_at(i);
	save();
	if (clip_open()) clip_redraw();
}
void clip_button(bool pressed) {
	int h = chit(c.mx, c.my);
	if (pressed) { c.press = h; return; }
	if (h != c.press) return;
	if (h == HIT_CLEAR) clip_clear();
	else if (h >= HIT_PIN) {
		c.it[h - HIT_PIN].pinned = !c.it[h - HIT_PIN].pinned;
		save();
		cdraw();
	} else if (h >= HIT_DEL) {
		remove_at(h - HIT_DEL);
		save();
		clip_redraw();
	} else if (h >= 0) pick(h);
}
void clip_scroll(double d) {
	c.scroll += d > 0 ? 48 : -48;
	clamp_scroll();
	cdraw();
}
static void show_sel(void) {
	int y = row_y(c.sel) + c.scroll, rh = row_h(c.sel);
	if (y - c.scroll < HEAD) c.scroll = y - HEAD;
	if (y + rh - c.scroll > c.h - 8) c.scroll = y + rh - (c.h - 8);
	clamp_scroll();
}
bool clip_key(uint32_t sym) {
	if (!c.surf) return false;
	switch (sym) {
	case XKB_KEY_Escape: clip_close(); break;
	case XKB_KEY_Up: if (c.sel > 0) c.sel--; show_sel(); cdraw(); break;
	case XKB_KEY_Down: if (c.sel < c.n - 1) c.sel++; show_sel(); cdraw(); break;
	case XKB_KEY_Return: case XKB_KEY_KP_Enter: pick(c.sel); break;
	case XKB_KEY_Delete: if (c.sel < c.n) { remove_at(c.sel); save(); clip_redraw(); } break;
	}
	return true;
}

void clip_dump(FILE *f) {
	fprintf(f, "clip\t%d\t%d\t%d\t%d\n", c.enabled, c.n, c.surf ? c.h : 0, c.dev != NULL);
	for (int i = 0; i < c.n; i++)
		fprintf(f, "citem\t%d\t%d\t%d\t%d\t%.40s\n", i, c.it[i].image, c.it[i].pinned,
			row_y(i) + row_h(i) / 2, c.it[i].image ? "image" : c.it[i].preview);
}
