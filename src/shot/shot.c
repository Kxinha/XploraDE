/* xde-shot: built in screenshot tool, Flameshot style.
 *   xde-shot        frozen screen, drag a region (click = whole monitor, Enter = monitor
 *                   under the pointer, Esc / right click = cancel)
 *   xde-shot -f     every monitor at once, no questions
 * The picture goes to Pictures/Screenshots and to the clipboard (image/png).
 * The process stays only while it owns the clipboard, like wl-copy. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <png.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <systemd/sd-bus.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "../common/look.h"

#define MAXOUT 8

struct out {
	struct wl_output *wl;
	struct zxdg_output_v1 *xo;
	char name[32];
	int x, y, w, h;                 /* logical */
	/* frozen capture */
	struct zwlr_screencopy_frame_v1 *fr;
	struct wl_buffer *cbuf;
	uint32_t *px;                   /* XRGB, top row first after capture */
	size_t size;
	int pw, ph, stride;
	uint32_t fmt;
	bool yinv, ready, failed;
	/* overlay */
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct wp_viewport *vp;
	struct wl_buffer *obuf, *ob[2];
	uint32_t *op[2];
	size_t osize;
	bool configured, obusy[2], dirty;
};

static struct {
	struct wl_display *dpy;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_pointer *ptr;
	struct wl_keyboard *kbd;
	struct zwlr_layer_shell_v1 *layer;
	struct zwlr_screencopy_manager_v1 *sc;
	struct zxdg_output_manager_v1 *xom;
	struct wp_viewporter *vpr;
	struct wl_data_device_manager *ddm;
	struct wl_data_device *dd;
	struct wl_cursor_theme *ctheme;
	struct wl_surface *csurf;
	struct out o[MAXOUT];
	int n;
	struct xkb_context *xkb;
	struct xkb_keymap *km;
	struct xkb_state *xks;
	struct fcft_font *font;
	struct xde_theme theme;
	/* selection, logical coordinates on output cur */
	struct out *cur;
	double mx, my, ax, ay;
	bool dragging, full, done, quit;
	uint32_t serial;
	/* result */
	unsigned char *png;
	size_t png_len;
} S;

/* ---------- capture ---------- */
/* shm formats we can read; real GPUs often offer only one, e.g. BGR888 (24 bit) */
static int fmt_rank(uint32_t f) {
	switch (f) {
	case WL_SHM_FORMAT_XRGB8888: case WL_SHM_FORMAT_ARGB8888: return 3;
	case WL_SHM_FORMAT_XBGR8888: case WL_SHM_FORMAT_ABGR8888: return 2;
	case WL_SHM_FORMAT_BGR888: case WL_SHM_FORMAT_RGB888: return 1;
	}
	return 0;
}
static void f_buffer(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
	struct out *o = d;
	if (fmt_rank(fmt) <= (o->stride ? fmt_rank(o->fmt) : 0)) return;
	o->fmt = fmt; o->pw = w; o->ph = h; o->stride = stride;
}
/* any readable layout -> XRGB8888, top row first, owned by o (malloc) */
static bool to_xrgb(struct out *o, const uint8_t *src, uint32_t fmt, int stride, bool yinv) {
	uint32_t *dst = malloc((size_t)o->pw * o->ph * 4);
	if (!dst) return false;
	for (int y = 0; y < o->ph; y++) {
		const uint8_t *s = src + (size_t)(yinv ? o->ph - 1 - y : y) * stride;
		uint32_t *d = dst + (size_t)y * o->pw;
		switch (fmt) {
		case WL_SHM_FORMAT_XRGB8888: case WL_SHM_FORMAT_ARGB8888:
			memcpy(d, s, (size_t)o->pw * 4);
			break;
		case WL_SHM_FORMAT_XBGR8888: case WL_SHM_FORMAT_ABGR8888:
			for (int x = 0; x < o->pw; x++, s += 4) d[x] = (uint32_t)s[0] << 16 | s[1] << 8 | s[2];
			break;
		case WL_SHM_FORMAT_BGR888: /* bytes R G B */
			for (int x = 0; x < o->pw; x++, s += 3) d[x] = (uint32_t)s[0] << 16 | s[1] << 8 | s[2];
			break;
		default: /* RGB888: bytes B G R */
			for (int x = 0; x < o->pw; x++, s += 3) d[x] = (uint32_t)s[2] << 16 | s[1] << 8 | s[0];
			break;
		}
	}
	o->px = dst;
	o->stride = o->pw * 4;
	o->fmt = WL_SHM_FORMAT_XRGB8888;
	return true;
}
static void f_flags(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fl) {
	((struct out *)d)->yinv = fl & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT;
}
static void f_ready(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t a, uint32_t b, uint32_t c) {
	struct out *o = d;
	uint8_t *shm = (uint8_t *)o->px;
	o->px = NULL;
	bool ok = to_xrgb(o, shm, o->fmt, o->stride, o->yinv);
	munmap(shm, o->size);
	if (o->cbuf) { wl_buffer_destroy(o->cbuf); o->cbuf = NULL; }
	if (ok) o->ready = true;
	else o->failed = true;
}
static void f_failed(void *d, struct zwlr_screencopy_frame_v1 *f) { ((struct out *)d)->failed = true; }
static void f_damage(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {}
static void f_dmabuf(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h) {}
static struct wl_buffer *shm_buf(int w, int h, int stride, uint32_t fmt, void **px, size_t *size) {
	*size = (size_t)stride * h;
	int fd = memfd_create("xde-shot", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, *size) < 0) { if (fd >= 0) close(fd); return NULL; }
	*px = mmap(NULL, *size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (*px == MAP_FAILED) { close(fd); *px = NULL; return NULL; }
	struct wl_shm_pool *pool = wl_shm_create_pool(S.shm, fd, *size);
	struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, stride, fmt);
	wl_shm_pool_destroy(pool);
	close(fd);
	return b;
}
static void f_buffer_done(void *d, struct zwlr_screencopy_frame_v1 *f) {
	struct out *o = d;
	void *px;
	if (!o->pw || !(o->cbuf = shm_buf(o->pw, o->ph, o->stride, o->fmt, &px, &o->size))) { o->failed = true; return; }
	o->px = px;
	zwlr_screencopy_frame_v1_copy(f, o->cbuf);
}
static const struct zwlr_screencopy_frame_v1_listener frame_l = {
	.buffer = f_buffer, .flags = f_flags, .ready = f_ready, .failed = f_failed,
	.damage = f_damage, .linux_dmabuf = f_dmabuf, .buffer_done = f_buffer_done,
};

/* ---------- output geometry ---------- */
static void xo_pos(void *d, struct zxdg_output_v1 *x, int32_t a, int32_t b) { ((struct out *)d)->x = a; ((struct out *)d)->y = b; }
static void xo_size(void *d, struct zxdg_output_v1 *x, int32_t w, int32_t h) { ((struct out *)d)->w = w; ((struct out *)d)->h = h; }
static void xo_done(void *d, struct zxdg_output_v1 *x) {}
static void xo_name(void *d, struct zxdg_output_v1 *x, const char *n) {}
static void xo_desc(void *d, struct zxdg_output_v1 *x, const char *n) {}
static const struct zxdg_output_v1_listener xo_l = { xo_pos, xo_size, xo_done, xo_name, xo_desc };

static void wo_geo(void *d, struct wl_output *w, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *mk, const char *md, int32_t tr) {}
static void wo_mode(void *d, struct wl_output *w, uint32_t f, int32_t wd, int32_t ht, int32_t r) {}
static void wo_done(void *d, struct wl_output *w) {}
static void wo_scale(void *d, struct wl_output *w, int32_t f) {}
static void wo_name(void *d, struct wl_output *w, const char *n) { snprintf(((struct out *)d)->name, sizeof(((struct out *)d)->name), "%s", n); }
static void wo_desc(void *d, struct wl_output *w, const char *n) {}
static const struct wl_output_listener wo_l = { wo_geo, wo_mode, wo_done, wo_scale, wo_name, wo_desc };

/* Outputs that wlroots screencopy cannot read (the compositor shows them through a
 * linear copy on a second GPU): ask xde itself for its last frame, as a memfd. */
static bool compositor_copy(struct out *o) {
	const char *rt = getenv("XDG_RUNTIME_DIR"), *wd = getenv("WAYLAND_DISPLAY");
	if (!rt || !o->name[0]) return false;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "%s/xde-shot-%s.sock", rt, wd && *wd ? wd : "wayland-0");
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (s < 0) return false;
	struct timeval tv = { 2, 0 };
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	bool ok = false;
	char req[64], buf[128] = { 0 };
	snprintf(req, sizeof(req), "copy %s\n", o->name);
	if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0 && write(s, req, strlen(req)) == (ssize_t)strlen(req)) {
		union { char b[CMSG_SPACE(sizeof(int))]; struct cmsghdr al; } cb;
		struct iovec iov = { buf, sizeof(buf) - 1 };
		struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cb.b, .msg_controllen = sizeof(cb.b) };
		ssize_t n = recvmsg(s, &m, 0);
		struct cmsghdr *c = n > 0 ? CMSG_FIRSTHDR(&m) : NULL;
		int fd = -1, w, h, stride;
		uint32_t fmt;
		if (c && c->cmsg_type == SCM_RIGHTS) memcpy(&fd, CMSG_DATA(c), sizeof(int));
		if (fd >= 0 && sscanf(buf, "OK %d %d %d %u", &w, &h, &stride, &fmt) == 4 && w > 0 && h > 0 && stride >= w * 3) {
			size_t size = (size_t)stride * h;
			uint8_t *p = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
			if (p != MAP_FAILED) {
				o->pw = w; o->ph = h;
				ok = to_xrgb(o, p, fmt, stride, false);
				munmap(p, size);
			}
		}
		if (fd >= 0) close(fd);
	}
	close(s);
	return ok;
}

/* A new Print replaces an older xde-shot (one stuck on an overlay or serving the clipboard). */
static void single_instance(void) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (!rt) return;
	char path[512], buf[32] = { 0 };
	snprintf(path, sizeof(path), "%s/xde-shot.pid", rt);
	int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0) return;
	if (read(fd, buf, sizeof(buf) - 1) > 0) {
		pid_t old = atoi(buf);
		char exe[64], comm[32] = { 0 };
		snprintf(exe, sizeof(exe), "/proc/%d/comm", old);
		int cf = old > 1 && old != getpid() ? open(exe, O_RDONLY | O_CLOEXEC) : -1;
		if (cf >= 0) {
			if (read(cf, comm, sizeof(comm) - 1) > 0 && !strncmp(comm, "xde-shot", 8)) kill(old, SIGTERM);
			close(cf);
		}
	}
	snprintf(buf, sizeof(buf), "%d\n", getpid());
	if (ftruncate(fd, 0) == 0 && pwrite(fd, buf, strlen(buf), 0) < 0) {}
	close(fd);
}

static void notify_fail(const char *why) {
	sd_bus *bus = NULL;
	if (sd_bus_open_user(&bus) < 0) return;
	sd_bus_call_method(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
		"org.freedesktop.Notifications", "Notify", NULL, NULL, "susssasa{sv}i",
		"Screenshot", 0, "dialog-error", "Screenshot failed", why, 0, 0, 5000);
	sd_bus_flush_close_unref(bus);
}

/* ---------- png ---------- */
static void png_mem(png_structp p, png_bytep data, png_size_t len) {
	if (!S.png || len > (size_t)-1 - S.png_len) return;
	unsigned char *n = realloc(S.png, S.png_len + len);
	if (!n) return;
	S.png = n;
	memcpy(S.png + S.png_len, data, len);
	S.png_len += len;
}
static void png_flush(png_structp p) {}

/* physical rect of output o -> S.png */
static bool encode(struct out *o, int x, int y, int w, int h) {
	free(S.png);
	S.png = malloc(1);
	S.png_len = 0;
	png_structp p = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	png_infop info = p ? png_create_info_struct(p) : NULL;
	uint8_t *row = malloc((size_t)w * 3);
	bool ok = false;
	if (info && row && !setjmp(png_jmpbuf(p))) {
		png_set_write_fn(p, NULL, png_mem, png_flush);
		png_set_IHDR(p, info, w, h, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
			PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
		png_set_compression_level(p, 3);
		png_write_info(p, info);
		for (int j = 0; j < h; j++) {
			const uint32_t *s = (const uint32_t *)((uint8_t *)o->px + (size_t)(y + j) * o->stride) + x;
			for (int i = 0; i < w; i++) { row[i * 3] = s[i] >> 16; row[i * 3 + 1] = s[i] >> 8; row[i * 3 + 2] = s[i]; }
			png_write_row(p, row);
		}
		png_write_end(p, NULL);
		ok = S.png_len > 0;
	}
	png_destroy_write_struct(&p, &info);
	free(row);
	return ok;
}

/* every output on one canvas at its logical position (scaled outputs are resampled) */
static bool encode_all(void) {
	int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
	for (int i = 0; i < S.n; i++) {
		struct out *o = &S.o[i];
		if (!o->ready) continue;
		if (o->x < x0) x0 = o->x;
		if (o->y < y0) y0 = o->y;
		if (o->x + o->w > x1) x1 = o->x + o->w;
		if (o->y + o->h > y1) y1 = o->y + o->h;
	}
	if (x1 <= x0 || y1 <= y0) return false;
	int nready = 0;
	struct out *only = NULL;
	for (int i = 0; i < S.n; i++) if (S.o[i].ready) { nready++; only = &S.o[i]; }
	if (nready == 1) return encode(only, 0, 0, only->pw, only->ph);
	struct out all = { .pw = x1 - x0, .ph = y1 - y0 };
	all.stride = all.pw * 4;
	all.px = calloc((size_t)all.pw * all.ph, 4);
	if (!all.px) return false;
	for (int i = 0; i < S.n; i++) {
		struct out *o = &S.o[i];
		if (!o->ready || !o->w || !o->h) continue;
		for (int y = 0; y < o->h; y++) {
			int sy = y * o->ph / o->h;
			const uint32_t *s = (const uint32_t *)((uint8_t *)o->px + (size_t)sy * o->stride);
			uint32_t *d = all.px + (size_t)(o->y - y0 + y) * all.pw + (o->x - x0);
			for (int x = 0; x < o->w; x++) d[x] = s[x * o->pw / o->w];
		}
	}
	bool ok = encode(&all, 0, 0, all.pw, all.ph);
	free(all.px);
	return ok;
}

static void save_and_notify(void) {
	const char *home = getenv("HOME");
	char dir[512], line[512], cfg[512];
	const char *xc = getenv("XDG_CONFIG_HOME");
	if (xc && *xc) snprintf(cfg, sizeof(cfg), "%s/user-dirs.dirs", xc);
	else snprintf(cfg, sizeof(cfg), "%s/.config/user-dirs.dirs", home ? home : "");
	snprintf(dir, sizeof(dir), "%s/Pictures", home ? home : "/tmp");
	FILE *f = fopen(cfg, "r");
	if (f) {
		while (fgets(line, sizeof(line), f)) {
			if (strncmp(line, "XDG_PICTURES_DIR=\"", 18)) continue;
			char *v = line + 18, *e = strchr(v, '"');
			if (e) *e = 0;
			if (!strncmp(v, "$HOME", 5)) snprintf(dir, sizeof(dir), "%s%s", home, v + 5);
			else snprintf(dir, sizeof(dir), "%s", v);
		}
		fclose(f);
	}
	mkdir(dir, 0755);
	strncat(dir, "/Screenshots", sizeof(dir) - strlen(dir) - 1);
	mkdir(dir, 0755);
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	char stamp[64], path[700];
	strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S", &tm);
	snprintf(path, sizeof(path), "%s/Screenshot %s.png", dir, stamp);
	for (int k = 2; access(path, F_OK) == 0 && k < 100; k++)
		snprintf(path, sizeof(path), "%s/Screenshot %s (%d).png", dir, stamp, k);
	FILE *o = fopen(path, "wb");
	bool ok = o && fwrite(S.png, 1, S.png_len, o) == S.png_len;
	if (o) ok = fclose(o) == 0 && ok;
	printf("%s\n", ok ? path : "");
	fflush(stdout);
	sd_bus *bus = NULL;
	if (sd_bus_open_user(&bus) >= 0) {
		char body[800];
		snprintf(body, sizeof(body), ok ? "Copied to the clipboard and saved to %s" : "Copied to the clipboard (could not save to %s)", dir);
		sd_bus_call_method(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
			"org.freedesktop.Notifications", "Notify", NULL, NULL, "susssasa{sv}i",
			"Screenshot", 0, ok ? path : "camera-photo", "Screenshot taken", body, 0, 0, 4000);
		sd_bus_flush_close_unref(bus);
	}
}

/* ---------- clipboard ---------- */
static void ds_target(void *d, struct wl_data_source *s, const char *m) {}
static void ds_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd) {
	size_t off = 0;
	while (off < S.png_len) {
		ssize_t w = write(fd, S.png + off, S.png_len - off);
		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) break;
		off += w;
	}
	close(fd);
}
static void ds_cancelled(void *d, struct wl_data_source *s) { wl_data_source_destroy(s); S.quit = true; }
static void ds_dnd(void *d, struct wl_data_source *s) {}
static void ds_action(void *d, struct wl_data_source *s, uint32_t a) {}
static const struct wl_data_source_listener ds_l = { ds_target, ds_send, ds_cancelled, ds_dnd, ds_dnd, ds_action };

static void overlays_close(void) {
	for (int i = 0; i < S.n; i++) {
		struct out *o = &S.o[i];
		if (o->vp) wp_viewport_destroy(o->vp);
		if (o->ls) zwlr_layer_surface_v1_destroy(o->ls);
		if (o->surf) wl_surface_destroy(o->surf);
		o->vp = NULL; o->ls = NULL; o->surf = NULL;
	}
}

static void finish(struct out *o, int lx, int ly, int lw, int lh) {
	S.done = true;
	bool ok;
	if (!o) ok = encode_all();
	else {
		/* logical -> physical pixels of that output */
		double kx = (double)o->pw / o->w, ky = (double)o->ph / o->h;
		int x = (int)(lx * kx), y = (int)(ly * ky), w = (int)(lw * kx + 0.5), h = (int)(lh * ky + 0.5);
		if (x + w > o->pw) w = o->pw - x;
		if (y + h > o->ph) h = o->ph - y;
		ok = w > 0 && h > 0 && encode(o, x, y, w, h);
	}
	overlays_close();
	if (!ok) { S.quit = true; return; }
	save_and_notify();
	if (S.dd) {
		struct wl_data_source *src = wl_data_device_manager_create_data_source(S.ddm);
		wl_data_source_add_listener(src, &ds_l, NULL);
		wl_data_source_offer(src, "image/png");
		wl_data_device_set_selection(S.dd, src, S.serial);
		/* stay as the clipboard owner; xde-shot ends when something else is copied */
	} else S.quit = true;
	/* free the frozen frames: only the png is kept while serving the clipboard */
	for (int i = 0; i < S.n; i++)
		if (S.o[i].px) { free(S.o[i].px); S.o[i].px = NULL; }
}

/* ---------- overlay drawing ---------- */
static void sel_rect(double *x, double *y, double *w, double *h) {
	*x = S.ax < S.mx ? S.ax : S.mx; *y = S.ay < S.my ? S.ay : S.my;
	*w = S.ax < S.mx ? S.mx - S.ax : S.ax - S.mx; *h = S.ay < S.my ? S.my - S.ay : S.ay - S.my;
}

static void ov_draw(struct out *o);
static void obuf_release(void *d, struct wl_buffer *b) {
	struct out *o = d;
	for (int k = 0; k < 2; k++) if (o->ob[k] == b) o->obusy[k] = false;
	if (o->dirty) ov_draw(o); /* motion came while the compositor held the buffer */
}
static const struct wl_buffer_listener obuf_l = { .release = obuf_release };

static void ov_draw(struct out *o) {
	if (!o->configured || !o->surf || !o->px) return;
	o->dirty = false;
	if (S.full) { /* invisible 1x1: only there to receive keyboard focus */
		if (o->obuf) return;
		void *px;
		o->obuf = shm_buf(1, 1, 4, WL_SHM_FORMAT_ARGB8888, &px, &o->osize);
		if (!o->obuf) return;
		*(uint32_t *)px = 0;
		wl_surface_attach(o->surf, o->obuf, 0, 0);
		wl_surface_commit(o->surf);
		return;
	}
	int bi = !o->obusy[0] ? 0 : !o->obusy[1] ? 1 : -1;
	if (bi < 0) { o->dirty = true; return; } /* both held: redraw on release */
	if (!o->ob[bi]) {
		void *px;
		o->ob[bi] = shm_buf(o->pw, o->ph, o->pw * 4, WL_SHM_FORMAT_XRGB8888, &px, &o->osize);
		if (!o->ob[bi]) return;
		o->op[bi] = px;
		wl_buffer_add_listener(o->ob[bi], &obuf_l, o);
	}
	uint32_t *opx = o->op[bi];
	double kx = (double)o->pw / o->w, ky = (double)o->ph / o->h;
	int sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
	if (S.dragging && S.cur == o) {
		double x, y, w, h;
		sel_rect(&x, &y, &w, &h);
		sx0 = (int)(x * kx); sy0 = (int)(y * ky); sx1 = (int)((x + w) * kx); sy1 = (int)((y + h) * ky);
	}
	for (int j = 0; j < o->ph; j++) {
		const uint32_t *s = (const uint32_t *)((uint8_t *)o->px + (size_t)j * o->stride);
		uint32_t *d = opx + (size_t)j * o->pw;
		bool rowin = j >= sy0 && j < sy1;
		for (int i = 0; i < o->pw; i++) {
			uint32_t p = s[i];
			if (rowin && i >= sx0 && i < sx1) d[i] = p | 0xff000000;
			else d[i] = (((p >> 1) & 0x7f7f7f) - ((p >> 3) & 0x1f1f1f)) | 0xff000000; /* ~62% darker */
		}
	}
	struct canvas c = { opx, o->pw, o->ph };
	if (sx1 > sx0) {
		uint32_t acc = S.theme.accent;
		paint_fill(&c, sx0, sy0, sx1 - sx0, 2, acc);
		paint_fill(&c, sx0, sy1 - 2, sx1 - sx0, 2, acc);
		paint_fill(&c, sx0, sy0, 2, sy1 - sy0, acc);
		paint_fill(&c, sx1 - 2, sy0, 2, sy1 - sy0, acc);
		char lab[48];
		snprintf(lab, sizeof(lab), "%d × %d", sx1 - sx0, sy1 - sy0);
		int tw = paint_text_width(S.font, lab) + 16, ty = sy0 > 34 ? sy0 - 32 : sy1 + 6;
		if (ty + 26 > o->ph) ty = sy0 + 6;
		look_panel(&c, sx0, ty, tw, 26, &S.theme);
		paint_text(&c, S.font, lab, sx0 + 8, ty + 18, sx0 + tw, S.theme.bar_fg);
	} else {
		const char *hint = "Drag to capture an area  ·  Click: whole screen  ·  Esc: cancel";
		int tw = paint_text_width(S.font, hint) + 24;
		look_panel(&c, (o->pw - tw) / 2, 24, tw, 32, &S.theme);
		paint_text(&c, S.font, hint, (o->pw - tw) / 2 + 12, 46, o->pw, S.theme.bar_fg);
	}
	wl_surface_attach(o->surf, o->ob[bi], 0, 0);
	wl_surface_damage_buffer(o->surf, 0, 0, o->pw, o->ph);
	wl_surface_commit(o->surf);
	o->obusy[bi] = true;
}
static void ls_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
	struct out *o = d;
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	if (w > 1 && h > 1) { o->w = w; o->h = h; }
	if (o->vp) wp_viewport_set_destination(o->vp, o->w, o->h);
	o->configured = true;
	ov_draw(o);
}
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *ls) { S.quit = true; }
static const struct zwlr_layer_surface_v1_listener ls_l = { ls_configure, ls_closed };

static struct out *out_of(struct wl_surface *s) {
	for (int i = 0; i < S.n; i++) if (S.o[i].surf && S.o[i].surf == s) return &S.o[i];
	return NULL;
}

/* ---------- input ---------- */
static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
	if (S.dragging) return;
	S.cur = out_of(s);
	S.mx = wl_fixed_to_double(x); S.my = wl_fixed_to_double(y);
	if (S.ctheme) {
		struct wl_cursor *cu = wl_cursor_theme_get_cursor(S.ctheme, "crosshair");
		if (!cu) cu = wl_cursor_theme_get_cursor(S.ctheme, "default");
		if (cu) {
			struct wl_cursor_image *im = cu->images[0];
			wl_surface_attach(S.csurf, wl_cursor_image_get_buffer(im), 0, 0);
			wl_surface_damage_buffer(S.csurf, 0, 0, im->width, im->height);
			wl_surface_commit(S.csurf);
			wl_pointer_set_cursor(p, serial, S.csurf, im->hotspot_x, im->hotspot_y);
		}
	}
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
	S.mx = wl_fixed_to_double(x); S.my = wl_fixed_to_double(y);
	if (S.dragging && S.cur) ov_draw(S.cur);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t b, uint32_t st) {
	S.serial = serial;
	if (S.done) return;
	if (b == BTN_RIGHT) { S.done = S.quit = true; return; }
	if (b != BTN_LEFT || !S.cur) return;
	if (st == WL_POINTER_BUTTON_STATE_PRESSED) {
		S.dragging = true;
		S.ax = S.mx; S.ay = S.my;
		return;
	}
	if (!S.dragging) return;
	double x, y, w, h;
	sel_rect(&x, &y, &w, &h);
	S.dragging = false;
	if (w < 4 || h < 4) finish(S.cur, 0, 0, S.cur->w, S.cur->h); /* a click takes the monitor */
	else finish(S.cur, (int)x, (int)y, (int)(w + 0.5), (int)(h + 0.5));
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_src(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {}
static void p_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener ptr_l = { .enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button,
	.axis = p_axis, .frame = p_frame, .axis_source = p_src, .axis_stop = p_stop, .axis_discrete = p_disc };

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size) {
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return;
	xkb_state_unref(S.xks);
	xkb_keymap_unref(S.km);
	S.km = xkb_keymap_new_from_string(S.xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	munmap(map, size);
	S.xks = S.km ? xkb_state_new(S.km) : NULL;
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *a) {
	S.serial = serial;
	/* -f: the 1x1 helper only exists to get a serial for the clipboard */
	if (S.full && !S.done) finish(NULL, 0, 0, 0, 0);
}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t st) {
	S.serial = serial;
	if (st != WL_KEYBOARD_KEY_STATE_PRESSED || S.done || !S.xks) return;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(S.xks, key + 8);
	if (sym == XKB_KEY_Escape) S.done = S.quit = true;
	else if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space) && S.cur)
		finish(S.cur, 0, 0, S.cur->w, S.cur->h);
	else if (sym == XKB_KEY_Print || sym == XKB_KEY_a || sym == XKB_KEY_A) finish(NULL, 0, 0, 0, 0);
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {
	if (S.xks) xkb_state_update_mask(S.xks, a, b, c, 0, 0, g);
}
static void k_rep(void *d, struct wl_keyboard *k, int32_t r, int32_t de) {}
static const struct wl_keyboard_listener kbd_l = { k_keymap, k_enter, k_leave, k_key, k_mods, k_rep };

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !S.ptr) {
		S.ptr = wl_seat_get_pointer(s);
		wl_pointer_add_listener(S.ptr, &ptr_l, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !S.kbd) {
		S.kbd = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(S.kbd, &kbd_l, NULL);
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_l = { seat_caps, seat_name };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
	if (!strcmp(iface, wl_compositor_interface.name)) S.comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name)) S.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !S.seat) {
		S.seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
		wl_seat_add_listener(S.seat, &seat_l, NULL);
	} else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) S.layer = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
	else if (!strcmp(iface, zwlr_screencopy_manager_v1_interface.name)) S.sc = wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, ver < 3 ? ver : 3);
	else if (!strcmp(iface, zxdg_output_manager_v1_interface.name)) S.xom = wl_registry_bind(r, name, &zxdg_output_manager_v1_interface, 2);
	else if (!strcmp(iface, wp_viewporter_interface.name)) S.vpr = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
	else if (!strcmp(iface, wl_data_device_manager_interface.name)) S.ddm = wl_registry_bind(r, name, &wl_data_device_manager_interface, ver < 3 ? ver : 3);
	else if (!strcmp(iface, wl_output_interface.name) && S.n < MAXOUT) {
		struct out *o = &S.o[S.n++];
		o->wl = wl_registry_bind(r, name, &wl_output_interface, ver < 4 ? ver : 4);
		wl_output_add_listener(o->wl, &wo_l, o);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener reg_l = { reg_global, reg_remove };

int main(int argc, char **argv) {
	S.full = argc > 1 && (!strcmp(argv[1], "-f") || !strcmp(argv[1], "--full"));
	signal(SIGPIPE, SIG_IGN);
	single_instance();
	S.dpy = wl_display_connect(NULL);
	if (!S.dpy) { fprintf(stderr, "xde-shot: no Wayland display\n"); return 1; }
	wl_registry_add_listener(wl_display_get_registry(S.dpy), &reg_l, NULL);
	wl_display_roundtrip(S.dpy);
	if (!S.sc || !S.shm || !S.comp || !S.layer || !S.n) { fprintf(stderr, "xde-shot: compositor lacks screencopy/layer-shell\n"); return 1; }
	S.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	for (int i = 0; i < S.n; i++) {
		struct out *o = &S.o[i];
		if (S.xom) { o->xo = zxdg_output_manager_v1_get_xdg_output(S.xom, o->wl); zxdg_output_v1_add_listener(o->xo, &xo_l, o); }
		o->fr = zwlr_screencopy_manager_v1_capture_output(S.sc, 0, o->wl);
		zwlr_screencopy_frame_v1_add_listener(o->fr, &frame_l, o);
	}
	wl_display_roundtrip(S.dpy); /* names */
	const char *only_sock = getenv("XDE_SHOT_TEST_SOCKET"); /* test hook: pretend screencopy failed here */
	for (int i = 0; i < S.n; i++) {
		struct out *o = &S.o[i];
		if (only_sock && !strcmp(only_sock, o->name)) {
			zwlr_screencopy_frame_v1_destroy(o->fr);
			o->fr = NULL;
			if (o->cbuf) { wl_buffer_destroy(o->cbuf); o->cbuf = NULL; }
			if (o->px) { munmap(o->px, o->size); o->px = NULL; }
			o->ready = false;
			o->failed = true;
		}
	}
	/* wait for every capture, but never forever: a monitor that never answers is skipped */
	struct timespec t0, tn;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (int left = S.n; left > 0;) {
		wl_display_flush(S.dpy);
		clock_gettime(CLOCK_MONOTONIC, &tn);
		int ms = 3000 - (int)((tn.tv_sec - t0.tv_sec) * 1000 + (tn.tv_nsec - t0.tv_nsec) / 1000000);
		if (ms <= 0) break;
		struct pollfd pf = { wl_display_get_fd(S.dpy), POLLIN, 0 };
		if (wl_display_prepare_read(S.dpy) != 0) { wl_display_dispatch_pending(S.dpy); }
		else if (poll(&pf, 1, ms) > 0) { if (wl_display_read_events(S.dpy) < 0) return 1; wl_display_dispatch_pending(S.dpy); }
		else wl_display_cancel_read(S.dpy);
		left = 0;
		for (int i = 0; i < S.n; i++) if (!S.o[i].ready && !S.o[i].failed) left++;
	}
	int got = 0;
	for (int i = 0; i < S.n; i++) {
		struct out *o = &S.o[i];
		if (!o->ready && o->px) { munmap(o->px, o->size); o->px = NULL; }
		if (!o->ready && compositor_copy(o)) o->ready = true;
		got += o->ready;
	}
	if (!got) {
		fprintf(stderr, "xde-shot: no monitor could be captured\n");
		notify_fail("No monitor could be captured.");
		return 1;
	}
	for (int i = 0; i < S.n; i++) {
		struct out *o = &S.o[i];
		if (!o->w || !o->h) { o->w = o->pw; o->h = o->ph; }
	}
	if (S.ddm && S.seat) S.dd = wl_data_device_manager_get_data_device(S.ddm, S.seat);
	if (!S.full) {
		const char *size = getenv("XCURSOR_SIZE");
		S.ctheme = wl_cursor_theme_load(getenv("XCURSOR_THEME"), size ? atoi(size) : 24, S.shm);
		S.csurf = wl_compositor_create_surface(S.comp);
		fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
		S.font = paint_font("size=11");
		const char *dd = getenv("XDE_DATA_DIR");
		char dir[512], conf[600];
		themefile_paths(dir, sizeof(dir), conf, sizeof(conf));
		themefile_load(&S.theme, conf, dd ? dd : XDE_DATADIR);
	}
	bool helper = false;
	for (int i = 0; i < S.n; i++) {
		struct out *o = &S.o[i];
		if (!o->ready) continue;
		if (S.full && helper) break; /* the 1x1 helper only needs one output */
		helper = true;
		o->surf = wl_compositor_create_surface(S.comp);
		o->ls = zwlr_layer_shell_v1_get_layer_surface(S.layer, o->surf, o->wl, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "xde-shot");
		if (S.full) zwlr_layer_surface_v1_set_size(o->ls, 1, 1);
		else {
			zwlr_layer_surface_v1_set_anchor(o->ls, 15);
			zwlr_layer_surface_v1_set_exclusive_zone(o->ls, -1);
			if (S.vpr) o->vp = wp_viewporter_get_viewport(S.vpr, o->surf);
		}
		zwlr_layer_surface_v1_set_keyboard_interactivity(o->ls, 1);
		zwlr_layer_surface_v1_add_listener(o->ls, &ls_l, o);
		wl_surface_commit(o->surf);
	}
	while (!S.quit && wl_display_dispatch(S.dpy) >= 0) {}
	wl_display_roundtrip(S.dpy);
	return S.png_len ? 0 : 1;
}
