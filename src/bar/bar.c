/* xde-bar: the taskbar for Xplora DE.
 * Plain Wayland client, layer-shell surface, pixman + fcft drawing, no toolkit.
 * Idle cost: one poll() sleeping on the display fd, a minute aligned timerfd
 * for the clock and an inotify fd for theme changes. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "shell.h"
#include "tray.h"
#include "net.h"
#include "bt.h"
#include "audio.h"
#include "pins.h"
#include "clip.h"
#include "session.h"
#include "viewporter-client-protocol.h"

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif

struct bar_state b = { .hover = -1, .press = -1 };

/* ---------- shm buffers ---------- */

static void buf_release(void *data, struct wl_buffer *wl) {
	((struct buf *)data)->busy = false;
}
static const struct wl_buffer_listener buf_listener = { .release = buf_release };

static void buf_drop(struct buf *x) {
	if (!x->wl) return;
	wl_buffer_destroy(x->wl);
	munmap(x->px, x->size);
	x->wl = NULL;
	x->busy = false; /* a destroyed buffer is never released: free the slot */
}

void shm_bufs_free(struct buf bufs[2]) {
	buf_drop(&bufs[0]);
	buf_drop(&bufs[1]);
}

struct buf *shm_buf(struct buf bufs[2], int w, int h) {
	for (int i = 0; i < 2; i++) {
		struct buf *x = &bufs[i];
		if (x->busy) continue;
		if (x->wl && x->w == w && x->h == h) return x;
		buf_drop(x);
		int stride = w * 4;
		x->size = (size_t)stride * h;
		int fd = memfd_create("xde-shell", MFD_CLOEXEC);
		if (fd < 0) return NULL;
		if (ftruncate(fd, x->size) < 0) { close(fd); return NULL; }
		x->px = mmap(NULL, x->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		struct wl_shm_pool *pool = wl_shm_create_pool(b.shm, fd, x->size);
		x->wl = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
		wl_shm_pool_destroy(pool);
		close(fd);
		wl_buffer_add_listener(x->wl, &buf_listener, x);
		x->w = w;
		x->h = h;
		return x;
	}
	return NULL;
}

struct buf *surf_buf(struct wl_surface *s, struct buf bufs[2], int w, int h, struct canvas *c) {
	*c = hidpi_canvas(s, w, h);
	struct buf *x = shm_buf(bufs, c->pw, c->ph);
	if (x) c->px = x->px;
	return x;
}

/* ---------- layout ---------- */

int bar_order[MODULES] = { START, TASKS, DESKS, TRAY, BLUETOOTH, NETWORK, SOUND, CLOCK, BELL };
bool bar_hidden[MODULES], bar_left, bar_vertical, bar_main_only;
int bar_align = 1, bar_pos;
bool bar_autohide, bar_transparent, bar_locked;
int bar_opacity = 75;
static const char *pos_keys[] = { "bottom", "top", "left", "right" };
static const char *align_keys[] = { "center", "left", "startleft" };
static int first_task;
static const int hits[] = { 0, 1, HIT_DESK, HIT_TRAY, HIT_BT, HIT_NETWORK, HIT_SOUND, HIT_CLOCK, HIT_BELL };
static const char *keys[] = { "start", "windows", "desktops", "icons", "bluetooth", "network", "sound", "clock", "bell" };

/* The menu and the open apps always lead; status icons (tray, clock...) stay at the far end */
static void order_fix(void) {
	int o[MODULES], n = 0;
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < MODULES; i++) {
			int m = bar_order[i];
			if ((m == START || m == TASKS) == !pass) o[n++] = m;
		}
	memcpy(bar_order, o, sizeof(o));
}

void bar_save(void) {
	order_fix();
	char value[128];
	int used = snprintf(value, sizeof(value), "%s", align_keys[bar_align]);
	for (int i = 0; i < MODULES; i++) {
		int m = bar_order[i];
		used += snprintf(value + used, sizeof(value) - used, " %s%s", bar_hidden[m] ? "-" : "", keys[m]);
	}
	themefile_conf_set(b.bar_conf, "layout", value);
	themefile_conf_set(b.bar_conf, "position", pos_keys[bar_pos]);
	themefile_conf_set(b.bar_conf, "screens", bar_main_only ? "main" : "all");
	bar_left = bar_align == 1;
	bars_sync(false);
}

static void bar_load(void) {
	char value[256];
	themefile_conf_get(b.bar_conf, "position", value, sizeof(value), "bottom");
	bar_pos = 0;
	for (int i = 0; i < 4; i++) if (!strcmp(value, pos_keys[i])) bar_pos = i;
	bar_vertical = bar_pos >= 2;
	themefile_conf_get(b.bar_conf, "screens", value, sizeof(value), "all");
	bar_main_only = !strcmp(value, "main");
	themefile_conf_get(b.bar_conf, "layout", value, sizeof(value), "");
	bool seen[MODULES] = {0};
	int n = 0;
	bar_align = 1; /* left */
	for (char *v = strtok(value, " "); v; v = strtok(NULL, " ")) {
		for (int a = 0; a < 3; a++) if (!strcmp(v, align_keys[a])) bar_align = a;
		bool hidden = *v == '-';
		for (int m = 0; m < MODULES; m++) if (!seen[m] && !strcmp(v + hidden, keys[m])) {
			bar_order[n++] = m;
			bar_hidden[m] = hidden;
			seen[m] = true;
		}
	}
	for (int m = 0; m < MODULES; m++) if (!seen[m]) { bar_order[n++] = m; bar_hidden[m] = false; }
	order_fix();
	if (!seen[DESKS]) { /* layout saved by an older version: next to the tray, not last */
		int at = 0;
		while (bar_order[at] != DESKS) at++;
		for (; at > 2; at--) bar_order[at] = bar_order[at - 1];
		bar_order[at] = DESKS;
	}
	bar_left = bar_align == 1;
	themefile_conf_get(b.bar_conf, "autohide", value, sizeof(value), "0");
	bar_autohide = atoi(value) != 0;
	themefile_conf_get(b.bar_conf, "transparent", value, sizeof(value), "0");
	bar_transparent = atoi(value) != 0;
	themefile_conf_get(b.bar_conf, "opacity", value, sizeof(value), "75");
	bar_opacity = atoi(value);
	if (bar_opacity < 10) bar_opacity = 10;
	if (bar_opacity > 100) bar_opacity = 100;
	themefile_conf_get(b.bar_conf, "locked", value, sizeof(value), "0");
	bar_locked = atoi(value) != 0;
	pins_load();
}

/* Taskbar buttons: pinned apps first (each holds its first open window,
 * more windows of the same app follow it), then the other windows. */
struct ent { int pin, win; };
static struct ent ents[MAXWIN + MAXPIN];
static int nent;
static void build_ents(void) {
	bool used[MAXWIN] = {0};
	nent = 0;
	for (int p = 0; p < pins_n(); p++) {
		int first = nent;
		ents[nent++] = (struct ent){ p, -1 };
		for (int w = 0; w < b.nwin; w++) {
			if (used[w] || !b.wins[w].nouts || !pins_match(p, b.wins[w].app_id)) continue;
			used[w] = true;
			if (ents[first].win < 0) ents[first].win = w;
			else ents[nent++] = (struct ent){ -1, w };
		}
	}
	for (int w = 0; w < b.nwin; w++) if (!used[w] && b.wins[w].nouts) ents[nent++] = (struct ent){ -1, w };
}

#define DESK_W 26
struct layout { int x[MODULES], w[MODULES], first, count; };
static int clock_width;

/* Shared geometry for drawing, clicks and scroll. Reserve status space first.
 * The leading group ends with the menu or the open apps, whichever comes last. */
static int blen(void) { return bar_vertical ? b.h : b.w; }   /* along the bar */
static int bthick(void) { return bar_vertical ? b.w : b.h; } /* across it */
static struct layout layout(void) {
	struct layout l = { .w = { TILE, 0, desks_n() > 1 ? desks_n() * DESK_W : 0, 0, bt_ok() ? 32 : 0, net_ok() ? 32 : 0,
		audio_ok() ? 32 : 0, bar_vertical ? 40 : clock_width, 32 } };
	int len = blen();
	int fixed = 16, last = -1;
	for (int i = 0; i < MODULES; i++) {
		int m = bar_order[i];
		if (bar_hidden[m]) l.w[m] = 0;
		else if (m == START || m == TASKS) last = i;
		if (l.w[m]) fixed += l.w[m] + GAP;
	}
	build_ents();
	int reserve = nent && !bar_hidden[TASKS] ? TILE + GAP : 0;
	tray_limit((len - fixed - reserve - GAP) / TRAY_W);
	if (!bar_hidden[TRAY] && tray_count()) {
		l.w[TRAY] = tray_count() * TRAY_W;
		fixed += l.w[TRAY] + GAP;
	}
	if (reserve && len > fixed) {
		l.count = (len - fixed) / (TILE + GAP);
		if (l.count > nent) l.count = nent;
		if (l.count) l.w[TASKS] = l.count * (TILE + GAP) - GAP;
		l.first = first_task > nent - l.count ? nent - l.count : first_task;
	}
	int right = len - 8, lead = 0;
	for (int i = MODULES - 1; i >= 0; i--) {
		int m = bar_order[i];
		if (!l.w[m]) continue;
		if (i <= last) { lead += l.w[m] + GAP; continue; }
		l.x[m] = right -= l.w[m];
		right -= GAP;
	}
	/* "startleft": Start sits on the leading edge, the windows stay centered */
	int edge = 8;
	bool split = bar_align == 2 && l.w[START] && bar_order[0] == START;
	if (split) { l.x[START] = edge; edge += l.w[START] + GAP; lead -= l.w[START] + GAP; }
	int x = (len - lead + GAP) / 2;
	if (x + lead > right) x = right - lead;
	if (bar_align == 1 || x < edge) x = edge;
	for (int i = split ? 1 : 0; i <= last; i++) {
		int m = bar_order[i];
		l.x[m] = x;
		if (l.w[m]) x += l.w[m] + GAP;
	}
	return l;
}

/* module rectangle in surface coordinates */
static void mod_rect(const struct layout *l, int m, int *x, int *y, int *w, int *h) {
	int top = (bthick() - TILE) / 2;
	if (bar_vertical) { *x = top; *y = l->x[m]; *w = TILE; *h = l->w[m]; }
	else { *x = l->x[m]; *y = top; *w = l->w[m]; *h = TILE; }
}

static int item_at(double px, double py) {
	double along = bar_vertical ? py : px, across = bar_vertical ? px : py;
	if (bthick() < TILE || across < 0 || across >= bthick()) return -1;
	struct layout l = layout();
	for (int m = 0; m < MODULES; m++) {
		int dx = (int)along - l.x[m];
		if (dx < 0 || dx >= l.w[m]) continue;
		if (m == TASKS) return dx % (TILE + GAP) < TILE ? 1 + l.first + dx / (TILE + GAP) : -1;
		if (m == TRAY) return HIT_TRAY + dx / TRAY_W;
		if (m == DESKS) return HIT_DESK + dx / DESK_W;
		return hits[m];
	}
	return -1;
}

static int tray_x0(void) { return layout().x[TRAY]; }

uint32_t tile_color(const char *s) {
	static const uint32_t pal[] = { 0xff2f7fb8, 0xff8a5cc7, 0xff2f9a5f, 0xffb0508f,
		0xffc8682c, 0xff2a8f92, 0xff6a5a9e, 0xffb84a5a }; /* same as deco.c */
	uint32_t hsh = 5381;
	for (; s && *s; s++) hsh = hsh * 33 + (unsigned char)*s;
	return pal[hsh % (sizeof(pal) / sizeof(pal[0]))];
}

/* ---------- drawing ---------- */

static void draw_start(struct canvas *c, int x, int y) {
	/* Xplora DE mark: an accent diamond with an X cut through it */
	float cx = x + TILE / 2.0f, cy = y + TILE / 2.0f, r = 11, k = paint_s(c);
	uint32_t acc = b.theme.accent;
	int W = paint_pw(c);
	for (int j = paint_at(c, y); j < paint_at(c, y + TILE); j++) {
		for (int i = paint_at(c, x); i < paint_at(c, x + TILE); i++) {
			float cov = 0;
			for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) {
				float fx = (i + (sx + 0.5f) / 4) / k - cx, fy = (j + (sy + 0.5f) / 4) / k - cy;
				if ((fx < 0 ? -fx : fx) + (fy < 0 ? -fy : fy) <= r) cov += 1.0f / 16;
			}
			if (cov > 0) c->px[j * W + i] = over(premul(acc, cov), c->px[j * W + i]);
		}
	}
	float d = 4.2f;
	paint_line(c, cx - d, cy - d, cx + d, cy + d, 2.2f, look_on_accent(&b.theme));
	paint_line(c, cx - d, cy + d, cx + d, cy - d, 2.2f, look_on_accent(&b.theme));
}

void draw_letter_tile(struct canvas *c, int x, int y, int size, const char *name) {
	const char *base = strrchr(name, '.');
	base = base && base[1] ? base + 1 : name;
	paint_rrect(c, x, y, size, size, size * 5 / 24.0f, tile_color(base));
	char letter[8] = {0};
	unsigned char ch = (unsigned char)base[0];
	letter[0] = (ch >= 'a' && ch <= 'z') ? ch - 32 : (ch ? ch : '?');
	struct fcft_font *f = size >= 28 ? b.font_big : b.font;
	int lw = paint_text_width(f, letter);
	int asc = f ? f->ascent : 12;
	paint_text(c, f, letter, x + (size - lw) / 2, y + size / 2 + asc / 2 - 1, c->w, 0xffffffff);
}

/* $XDG_RUNTIME_DIR/xde-icons/APP_ID.EXT. The .png is the window's own icon, saved by
 * the compositor for games and Wine apps that come through Xwayland. */
static bool own_icon(const char *app_id, char *out, size_t n, const char *ext) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (!rt || !app_id || !*app_id || *app_id == '.' || strchr(app_id, '/') || strlen(app_id) > 200) return false;
	return snprintf(out, n, "%s/xde-icons/%s.%s", rt, app_id, ext) < (int)n;
}

void draw_app_icon(struct canvas *c, int x, int y, int size, const char *app_id, const char *icon) {
	if (icon && *icon && icon_draw(c, x, y, size, icon)) return;
	if (app_id && *app_id && icon_draw(c, x, y, size, icon_for_app(app_id))) return;
	char p[600];
	if (own_icon(app_id, p, sizeof(p), "png") && !access(p, R_OK) && icon_draw(c, x, y, size, p)) return;
	draw_letter_tile(c, x, y, size, app_id && *app_id ? app_id : "?");
}

/* Title bars and Alt+Tab show the icon too: leave the ready pixels (16 and 48 px)
 * for the compositor, which then needs no icon code of its own (deco.c). */
static void publish_icon(const char *app_id, bool again) {
	char path[600], tmp[640], png[600];
	if (!own_icon(app_id, path, sizeof(path), "argb") || (!again && !access(path, F_OK))) return;
	const char *name = icon_for_app(app_id);
	if (!icon_get(name, 48)) name = own_icon(app_id, png, sizeof(png), "png") && !access(png, R_OK) ? png : NULL;
	const uint32_t *small = name ? icon_get(name, 16) : NULL, *big = name ? icon_get(name, 48) : NULL;
	if (small && big) {
		snprintf(tmp, sizeof(tmp), "%s.new", path);
		int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
		if (fd >= 0) {
			bool ok = write(fd, small, 16 * 16 * 4) == 16 * 16 * 4 && write(fd, big, 48 * 48 * 4) == 48 * 48 * 4;
			close(fd);
			if (!ok || rename(tmp, path) < 0) unlink(tmp);
		}
	}
	if (name) { icon_forget(name, 16); icon_forget(name, 48); }
}
static void publish_icons(void) {
	for (int i = 0; i < b.nwin; i++) if (b.wins[i].app_id) publish_icon(b.wins[i].app_id, true);
}

static void draw_app(struct canvas *c, struct win *w, const struct pin *p, int x, int y) {
	if (!w) { /* pinned app, not running */
		char id[160];
		snprintf(id, sizeof(id), "%s", p->id);
		char *dot = strstr(id, ".desktop");
		if (dot) *dot = 0;
		draw_app_icon(c, x + 8, y + 8, 24, id, p->icon);
		return;
	}
	/* Last dotted component reads best (org.kde.dolphin -> dolphin). */
	const char *id = w->app_id && *w->app_id ? w->app_id : (w->title ? w->title : "?");
	draw_app_icon(c, x + 8, y + 8, 24, id, p ? p->icon : NULL);
}

/* A module or app button takes the whole thickness of the bar, so the very edge
 * of the screen works too. bg = 0 for none; line = the strip facing the desktop. */
static void bar_cell(struct canvas *c, int along, int len, uint32_t bg, uint32_t line) {
	int t = bthick();
	struct { int a, d; } fill = { bar_pos == 0 || bar_pos == 3 ? 1 : 0, t - 1 }, ln = { bar_pos == 0 || bar_pos == 3 ? 0 : t - 2, 2 };
	if (bg && bar_vertical) paint_fill(c, fill.a, along, fill.d, len, bg);
	else if (bg) paint_fill(c, along, fill.a, len, fill.d, bg);
	if (line && bar_vertical) paint_fill(c, ln.a, along, ln.d, len, line);
	else if (line) paint_fill(c, along, ln.a, len, ln.d, line);
}

static void update_clock(void) {
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	strftime(b.clock_l1, sizeof(b.clock_l1), "%H:%M", &tm);
	strftime(b.clock_l2, sizeof(b.clock_l2), "%d/%m/%Y", &tm);
	int a = paint_text_width(b.font, b.clock_l1), c = paint_text_width(b.font, b.clock_l2);
	clock_width = (a > c ? a : c) + 20;
}

/* One taskbar per monitor (every taskbar lists every window).
 * b.surf/b.w/b.h always describe the "active" bar, the one the pointer was
 * last on; popups (menu, quick settings, tray) open on that monitor. */
#define MAXOUT 8
struct bout {
	uint32_t name;
	struct wl_output *out;
	char conn[32];      /* connector (wl_output v4 name), "" until known */
	int ox, oy;         /* position in the layout */
	bool done;          /* first wl_output.done seen */
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *lsurf;
	struct buf bufs[2];
	int w, h;
	bool configured, dirty;
	bool hidden;        /* auto hide: shrunk to a thin strip */
	struct wl_callback *frame;
};
static struct bout outs[MAXOUT];
static int nout;

static bool is_bar(struct wl_surface *s) {
	for (int i = 0; i < nout; i++) if (s && outs[i].surf == s) return true;
	return false;
}
static void set_active(struct bout *o) {
	if (b.surf != o->surf) b.hover = b.press = -1;
	b.surf = o->surf;
	b.active_output = o->out;
	if (o->w > 0) { b.w = o->w; b.h = o->h; }
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener frame_listener = { .done = frame_done };

static void draw_one(struct bout *o) {
	if (!o->configured || o->w <= 0) return;
	if (o->frame) { o->dirty = true; return; }
	struct canvas c;
	struct buf *x = surf_buf(o->surf, o->bufs, o->w, o->h, &c);
	if (!x) { o->dirty = true; return; }
	/* layout helpers read b.w/b.h and the hover state: point them at this bar */
	int sw = b.w, sh = b.h, shov = b.hover, spr = b.press;
	b.w = o->w; b.h = o->h;
	if (o->surf != b.surf) b.hover = b.press = -1;
	/* transparency is just alpha in the buffer: the compositor blends one
	 * strip, no blur, no extra pass */
	float alpha = bar_transparent ? bar_opacity / 100.0f : 1;
	if (alpha < 1) memset(x->px, 0, x->size); /* fills blend: drop the old frame */
	paint_fill(&c, 0, 0, b.w, b.h, (b.theme.bar_bg & 0xffffff) | (uint32_t)(alpha * 255 + 0.5f) << 24);
	/* hidden, or coming back while the surface is still the 2 px strip: nothing fits */
	if (o->hidden || (bar_vertical ? o->w : o->h) < BAR_H) goto commit;
	/* hairline on the edge that faces the desktop */
	uint32_t line = premul(b.theme.bar_border, 1);
	if (bar_pos == 0) paint_fill(&c, 0, 0, b.w, 1, line);
	else if (bar_pos == 1) paint_fill(&c, 0, b.h - 1, b.w, 1, line);
	else if (bar_pos == 2) paint_fill(&c, b.w - 1, 0, 1, b.h, line);
	else paint_fill(&c, 0, 0, 1, b.h, line);
	struct layout l = layout();
	int top = (bthick() - TILE) / 2;
	for (int k = -1; k < l.count; k++) {
		if (k < 0 && !l.w[START]) continue;
		int i = k < 0 ? 0 : 1 + l.first + k;
		int along = k < 0 ? l.x[START] : l.x[TASKS] + k * (TILE + GAP);
		int ix = bar_vertical ? top : along, iy = bar_vertical ? along : top;
		struct ent *e = i ? &ents[i - 1] : NULL;
		struct win *w = e && e->win >= 0 ? &b.wins[e->win] : NULL;
		bool active = w && w->activated, open = !i && menu_is_open() && b.surf == o->surf;
		uint32_t bg = 0;
		if (b.press == i && b.hover == i) bg = b.theme.bar_press;
		else if (active || open) bg = b.theme.sel_bg;
		else if (b.hover == i) bg = b.theme.bar_hover;
		bar_cell(&c, along, TILE, bg, active || open ? b.theme.accent : w ? b.theme.indicator : 0);
		if (i == 0) draw_start(&c, ix, iy);
		else draw_app(&c, w, pins_get(e->pin), ix, iy);
	}
	for (int i = 0; l.w[DESKS] && i < desks_n(); i++) {
		int dx, dy, dw, dh;
		mod_rect(&l, DESKS, &dx, &dy, &dw, &dh);
		if (bar_vertical) { dy += i * DESK_W; dh = DESK_W; }
		else { dx += i * DESK_W; dw = DESK_W; }
		bool cur = i == desks_current(), hov = b.hover == HIT_DESK + i;
		int bx = dx + dw / 2 - 11, by = dy + dh / 2 - 11;
		if (cur) look_sel(&c, bx, by, 22, 22, &b.theme);
		else {
			uint32_t bc = b.theme.indicator;
			paint_fill(&c, bx + 1, by, 20, 1, bc); paint_fill(&c, bx + 1, by + 21, 20, 1, bc);
			paint_fill(&c, bx, by + 1, 1, 20, bc); paint_fill(&c, bx + 21, by + 1, 1, 20, bc);
			if (hov) paint_rrect(&c, bx, by, 22, 22, 3, b.press == HIT_DESK + i ? b.theme.bar_press : b.theme.bar_hover);
		}
		char num[4];
		snprintf(num, sizeof(num), "%d", i + 1);
		paint_text(&c, b.font, num, dx + (dw - paint_text_width(b.font, num)) / 2,
			dy + dh / 2 + (b.font ? b.font->ascent : 12) / 2 - 1, dx + dw, cur ? b.theme.bar_fg : b.theme.bar_fg2);
	}
	if (l.w[TRAY]) tray_draw(&c, l.x[TRAY], top, b.hover - HIT_TRAY, b.press - HIT_TRAY);
	for (int m = BLUETOOTH; m < MODULES; m++) {
		int rx, ry, rw, rh;
		mod_rect(&l, m, &rx, &ry, &rw, &rh);
		if (!l.w[m]) continue;
		int gx = rx + rw / 2 - 8, gy = ry + rh / 2 - 8;
		bool open = qs_part() == hits[m] || (m == CLOCK && panel_current() == CALENDAR) ||
			(m == BELL && panel_current() == HISTORY);
		open = open && b.surf == o->surf;
		if (b.hover == hits[m] || open)
			bar_cell(&c, bar_vertical ? ry : rx, bar_vertical ? rh : rw, b.press == hits[m] ? b.theme.bar_press :
				open ? b.theme.sel_bg : b.theme.bar_hover, open ? b.theme.accent : 0);
		uint32_t fg = b.theme.bar_fg;
		if (m == NETWORK) draw_net_glyph(&c, gx, gy, fg);
		if (m == SOUND) draw_speaker(&c, gx, gy, 16, audio_volume(), audio_muted(), fg);
		if (m == BLUETOOTH) draw_bt_glyph(&c, gx + 3, gy, bt_powered() ? fg : b.theme.bar_fg2);
		if (m == CLOCK) {
			int asc = b.font ? b.font->ascent : 12;
			char dm[8];
			/* vertical bars are narrow: time over day/month */
			snprintf(dm, sizeof(dm), "%.5s", b.clock_l2);
			const char *lines[] = { b.clock_l1, bar_vertical ? dm : b.clock_l2 };
			for (int k = 0; k < 2; k++)
				paint_text(&c, b.font, lines[k], rx + (rw - paint_text_width(b.font, lines[k])) / 2,
					ry + 3 + k * 17 + (17 + asc) / 2 - 1, rx + rw, fg);
		}
		if (m == BELL) {
			paint_rrect(&c, gx + 2, gy + 1, 12, 12, 6, fg);
			paint_fill(&c, gx + 2, gy + 7, 12, 6, premul(fg, 1));
			paint_rrect(&c, gx + 4, gy + 3, 8, 10, 4, b.theme.bar_bg);
			paint_fill(&c, gx + 4, gy + 7, 8, 5, premul(b.theme.bar_bg, 1));
			paint_rrect(&c, gx, gy + 11, 16, 2, 1, fg);
			paint_rrect(&c, gx + 6, gy + 14, 4, 2, 1, fg);
			if (panel_unread()) paint_rrect(&c, gx + 10, gy - 2, 8, 8, 4, b.theme.accent);
		}
	}

commit:
	b.w = sw; b.h = sh; b.hover = shov; b.press = spr;
	/* The overflow menu and its hit targets belong to the active screen. */
	if ((sw != o->w || sh != o->h) && tray_total()) layout();
	hidpi_attach(o->surf, x->wl, o->w, o->h);
	struct wl_callback *cb = wl_surface_frame(o->surf);
	wl_callback_add_listener(cb, &frame_listener, o);
	o->frame = cb;
	wl_surface_commit(o->surf);
	x->busy = true;
	o->dirty = false;
}

static void rescale(void *o) { draw_one(o); }

static void draw(void) {
	for (int i = 0; i < nout; i++) if (outs[i].surf) draw_one(&outs[i]);
}

void draw_bar(void) { draw(); }

static void frame_done(void *data, struct wl_callback *cb, uint32_t t) {
	struct bout *o = data;
	wl_callback_destroy(cb);
	o->frame = NULL;
	if (o->dirty) draw_one(o);
}

/* ---------- foreign toplevels ---------- */

static struct win *win_of(struct zwlr_foreign_toplevel_handle_v1 *h) {
	for (int i = 0; i < b.nwin; i++) if (b.wins[i].h == h) return &b.wins[i];
	return NULL;
}

static void t_title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) {
	struct win *w = win_of(h);
	if (w) { free(w->title); w->title = strdup(s); }
}
static void t_app_id(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) {
	struct win *w = win_of(h);
	if (w) { free(w->app_id); w->app_id = strdup(s); w->icon_changed = true; }
}
static void win_out_del(struct win *w, struct wl_output *o) {
	for (int i = 0; i < w->nouts; i++) if (w->outs[i] == o) { w->outs[i] = w->outs[--w->nouts]; return; }
}
static void t_out_enter(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {
	struct win *w = win_of(h);
	if (!w || !o) return;
	win_out_del(w, o);
	if (w->nouts < 16) w->outs[w->nouts++] = o;
	w->moved |= w->nouts == 1;
}
static void t_out_leave(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {
	struct win *w = win_of(h);
	if (!w || !o) return;
	win_out_del(w, o);
	w->moved |= !w->nouts;
}
/* we are about to drop this wl_output: no leave event can name it any more */
void wins_forget_output(struct wl_output *o) {
	for (int i = 0; i < b.nwin; i++) win_out_del(&b.wins[i], o);
}
static void t_state(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *st) {
	struct win *w = win_of(h);
	if (!w) return;
	w->pending_activated = w->pending_minimized = false;
	uint32_t *s;
	wl_array_for_each(s, st) {
		if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) w->pending_activated = true;
		if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) w->pending_minimized = true;
	}
}
static void t_done(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
	struct win *w = win_of(h);
	if (!w) return;
	/* Browser tabs change title frequently. A title-only event cannot
	 * change a tile with a known application icon. */
	bool change = w->icon_changed || w->moved || !w->app_id || !*w->app_id ||
		w->activated != w->pending_activated || w->minimized != w->pending_minimized;
	w->activated = w->pending_activated;
	w->minimized = w->pending_minimized;
	if (w->icon_changed && w->app_id) publish_icon(w->app_id, false);
	w->icon_changed = w->moved = false;
	if (change) draw();
}
static void t_closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
	struct win *w = win_of(h);
	if (w) {
		free(w->title);
		free(w->app_id);
		int i = w - b.wins;
		memmove(&b.wins[i], &b.wins[i + 1], (b.nwin - i - 1) * sizeof(struct win));
		b.nwin--;
		if (first_task >= b.nwin + pins_n()) first_task = 0;
		b.hover = b.press = -1;
	}
	zwlr_foreign_toplevel_handle_v1_destroy(h);
	draw();
}
static void t_parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h,
		struct zwlr_foreign_toplevel_handle_v1 *p) {}
static const struct zwlr_foreign_toplevel_handle_v1_listener t_listener = {
	.title = t_title, .app_id = t_app_id, .output_enter = t_out_enter, .output_leave = t_out_leave,
	.state = t_state, .done = t_done, .closed = t_closed, .parent = t_parent,
};

static void m_toplevel(void *d, struct zwlr_foreign_toplevel_manager_v1 *m,
		struct zwlr_foreign_toplevel_handle_v1 *h) {
	if (b.nwin >= MAXWIN) { zwlr_foreign_toplevel_handle_v1_destroy(h); return; }
	b.wins[b.nwin++] = (struct win){ .h = h };
	zwlr_foreign_toplevel_handle_v1_add_listener(h, &t_listener, NULL);
}
static void m_finished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) {}
static const struct zwlr_foreign_toplevel_manager_v1_listener m_listener = {
	.toplevel = m_toplevel, .finished = m_finished,
};

/* ---------- auto hide ---------- */

static int hide_fd = -1;
static void hide_arm(int ms) {
	if (hide_fd < 0) return;
	struct itimerspec it = { .it_value = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L } };
	timerfd_settime(hide_fd, 0, &it, NULL);
}
static void bout_hidden(struct bout *o, bool hide) {
	if (!o->surf || o->hidden == hide) return;
	o->hidden = hide;
	int t = hide ? 2 : BAR_H;
	if (bar_vertical) zwlr_layer_surface_v1_set_size(o->lsurf, t, 0);
	else zwlr_layer_surface_v1_set_size(o->lsurf, 0, t);
	wl_surface_commit(o->surf);
}
static bool popups_open(void) {
	return menu_is_open() || qs_is_open() || panel_current() || tray_menu_open() || taskmenu_open() || clip_open();
}
/* show every bar (Start key, popups) and hide them again later */
static void bars_reveal(void) {
	if (!bar_autohide) return;
	for (int i = 0; i < nout; i++) bout_hidden(&outs[i], false);
	hide_arm(1200);
}
static void hide_tick(void) {
	if (!bar_autohide) { for (int i = 0; i < nout; i++) bout_hidden(&outs[i], false); return; }
	if (popups_open()) { hide_arm(700); return; }
	for (int i = 0; i < nout; i++)
		if (outs[i].surf && outs[i].surf != b.ptr_surf) bout_hidden(&outs[i], true);
}

/* ---------- pointer ---------- */

static void draw_active(void) {
	for (int i = 0; i < nout; i++)
		if (outs[i].surf && outs[i].surf == b.surf) draw_one(&outs[i]);
}
static void set_hover(int i) {
	if (i != b.hover) { b.hover = i; draw_active(); }
}
static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
		wl_fixed_t x, wl_fixed_t y) {
	b.ptr_surf = s;
	for (int i = 0; i < nout; i++)
		if (outs[i].surf && outs[i].surf == s && b.surf != s) {
			/* moving to another monitor's bar closes popups of the old one */
			if (menu_is_open()) menu_close();
			if (qs_is_open()) qs_close();
			if (tray_menu_open()) tray_menu_close();
			panel_close();
			taskmenu_close();
			set_active(&outs[i]);
		}
	for (int i = 0; i < nout; i++)
		if (outs[i].surf && outs[i].surf == s && outs[i].hidden) { bout_hidden(&outs[i], false); hide_arm(0); }
	if (taskmenu_owns(s)) { taskmenu_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (clip_owns(s)) { clip_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (panel_owns(s)) { panel_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (menu_owns(s)) { menu_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (notify_owns(s)) { notify_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (qs_owns(s)) { qs_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (tray_owns(s)) { tray_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (desktop_owns(s)) { desktop_enter(s, wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	b.px = wl_fixed_to_double(x); b.py = wl_fixed_to_double(y);
	set_hover(item_at(b.px, b.py));
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
	b.ptr_surf = NULL;
	if (bar_autohide && (is_bar(s) || taskmenu_owns(s))) hide_arm(700);
	if (taskmenu_owns(s)) { taskmenu_motion(-1, -1); return; }
	if (clip_owns(s)) { clip_leave(); return; }
	if (panel_owns(s)) { panel_motion(-1, -1); return; }
	if (menu_owns(s)) { menu_leave(); return; }
	if (notify_owns(s)) { notify_leave(); return; }
	if (qs_owns(s)) { qs_leave(); return; }
	if (tray_owns(s)) { tray_leave(); return; }
	if (desktop_owns(s)) { desktop_leave(s); return; }
	b.press = -1;
	set_hover(-1);
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
	if (taskmenu_owns(b.ptr_surf)) { taskmenu_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (clip_owns(b.ptr_surf)) { clip_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (panel_owns(b.ptr_surf)) { panel_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (b.ptr_surf && menu_owns(b.ptr_surf)) {
		menu_motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
		return;
	}
	if (b.ptr_surf && notify_owns(b.ptr_surf)) {
		notify_motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
		return;
	}
	if (b.ptr_surf && qs_owns(b.ptr_surf)) {
		qs_motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
		return;
	}
	if (b.ptr_surf && tray_owns(b.ptr_surf)) {
		tray_motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
		return;
	}
	if (b.ptr_surf && desktop_owns(b.ptr_surf)) {
		desktop_motion(wl_fixed_to_double(x), wl_fixed_to_double(y));
		return;
	}
	b.px = wl_fixed_to_double(x); b.py = wl_fixed_to_double(y);
	set_hover(item_at(b.px, b.py));
}
static bool is_task(int i) { return i >= 1 && i <= nent; }
static void activate(int i) {
	if (!is_task(i)) return;
	if (ents[i - 1].win < 0) { pins_launch(ents[i - 1].pin); return; }
	struct win *w = &b.wins[ents[i - 1].win];
	if (w->activated && !w->minimized) {
		zwlr_foreign_toplevel_handle_v1_set_minimized(w->h);
	} else {
		if (w->minimized) zwlr_foreign_toplevel_handle_v1_unset_minimized(w->h);
		zwlr_foreign_toplevel_handle_v1_activate(w->h, b.seat);
	}
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t,
		uint32_t button, uint32_t state) {
	bool pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
	if (taskmenu_owns(b.ptr_surf)) { if (button == BTN_LEFT) taskmenu_button(pressed); return; }
	if (clip_owns(b.ptr_surf)) { if (button == BTN_LEFT) clip_button(pressed); return; }
	if (pressed && taskmenu_open() && is_bar(b.ptr_surf)) { taskmenu_close(); if (button != BTN_LEFT) return; }
	if (b.ptr_surf && desktop_owns(b.ptr_surf)) {
		desktop_button(button, pressed, t, kb_ctrl(), kb_shift());
		return;
	}
	if (b.ptr_surf && tray_owns(b.ptr_surf)) {
		tray_button(pressed, button == BTN_RIGHT ? TRAY_RIGHT : button == BTN_MIDDLE ? TRAY_MIDDLE : TRAY_LEFT, t);
		return;
	}
	if (panel_owns(b.ptr_surf)) {
		if (button == BTN_LEFT) panel_button(pressed);
		return;
	}
	if (b.ptr_surf && menu_owns(b.ptr_surf)) {
		menu_button(button, pressed);
		return;
	}
	if (button != BTN_LEFT) {
		if (!is_bar(b.ptr_surf)) return;
		int i = item_at(b.px, b.py);
		if (is_task(i) && !kb_shift() && (button == BTN_RIGHT || button == BTN_MIDDLE)) {
			struct ent *e = &ents[i - 1];
			if (pressed) return;
			if (button == BTN_MIDDLE) { /* new instance */
				if (e->pin >= 0) pins_launch(e->pin);
				return;
			}
			struct layout l = layout();
			menu_close(); qs_close(); panel_close(); tray_menu_close();
			taskmenu_show(e->pin, e->win, e->win >= 0 ? b.wins[e->win].app_id : NULL,
				l.x[TASKS] + (i - 1 - l.first) * (TILE + GAP) + TILE / 2);
			return;
		}
		if (button == BTN_RIGHT && (i < HIT_TRAY || kb_shift())) {
			if (!pressed) panel_toggle(i >= HIT_TRAY ? ICONS : CUSTOMIZE);
		} else if (button == BTN_MIDDLE && i == HIT_SOUND) {
			if (pressed) audio_set_mute(!audio_muted());
		} else if ((button == BTN_RIGHT || button == BTN_MIDDLE) && i >= HIT_TRAY) {
			if (pressed) b.press = i;
			else {
				if (b.press == i) tray_click(i - HIT_TRAY, button == BTN_RIGHT ? TRAY_RIGHT : TRAY_MIDDLE,
					tray_x0() + (i - HIT_TRAY) * TRAY_W + TRAY_W / 2);
				b.press = -1;
			}
			draw_active();
		}
		return;
	}
	if (b.ptr_surf && notify_owns(b.ptr_surf)) {
		notify_button(state == WL_POINTER_BUTTON_STATE_PRESSED);
		return;
	}
	if (b.ptr_surf && qs_owns(b.ptr_surf)) {
		qs_button(state == WL_POINTER_BUTTON_STATE_PRESSED);
		return;
	}
	if (!is_bar(b.ptr_surf)) return;
	int i = item_at(b.px, b.py);
	if (pressed) b.press = i;
	else {
		if (b.press == i) {
			if (i != HIT_CLOCK && i != HIT_BELL) panel_close();
			if (i < HIT_TRAY && tray_menu_open()) tray_menu_close();
			if (i >= HIT_SOUND && i <= HIT_BT) qs_show(i);
			else if (i == HIT_CLOCK || i == HIT_BELL) panel_toggle(i == HIT_CLOCK ? CALENDAR : HISTORY);
			else if (i >= HIT_DESK && i < HIT_DESK + desks_n()) desks_go(i - HIT_DESK);
			else if (i >= HIT_TRAY) tray_click(i - HIT_TRAY, TRAY_LEFT,
				tray_x0() + (i - HIT_TRAY) * TRAY_W + TRAY_W / 2);
			else if (i == 0) { qs_close(); menu_toggle(); }
			else activate(i);
		} else if (b.press >= HIT_TRAY && b.press < HIT_TRAY + tray_count()) {
			/* tray drag: released beyond the bar edge that faces the screen = hide */
			bool off = bar_pos == 0 ? b.py < 0 : bar_pos == 1 ? b.py > b.h : bar_pos == 2 ? b.px > b.w : b.px < 0;
			if (i >= HIT_TRAY) tray_drop(b.press - HIT_TRAY, i - HIT_TRAY);
			else if (off) tray_drop(b.press - HIT_TRAY, -1);
		} else if (is_task(b.press) && is_task(i) && !bar_locked) {
			/* drag: pins reorder (saved), windows swap, a window dropped on
			 * a pin gets pinned there */
			struct ent a = ents[b.press - 1], c = ents[i - 1];
			if (a.pin >= 0 && c.pin >= 0) pins_move(a.pin, c.pin);
			else if (a.pin < 0 && c.pin < 0) {
				struct win tmp = b.wins[a.win];
				b.wins[a.win] = b.wins[c.win];
				b.wins[c.win] = tmp;
			} else if (a.pin < 0 && c.pin >= 0) {
				char id[160];
				if (pins_desktop_for_app(b.wins[a.win].app_id, id, sizeof(id)) && !pins_has(id)) {
					pins_toggle(id);
					pins_move(pins_n() - 1, c.pin);
				}
			}
			draw();
		}
		b.press = -1;
	}
	draw_active();
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
	if (a != WL_POINTER_AXIS_VERTICAL_SCROLL || !v) return;
	if (panel_owns(b.ptr_surf)) { panel_scroll(wl_fixed_to_double(v)); return; }
	if (clip_owns(b.ptr_surf)) { clip_scroll(wl_fixed_to_double(v)); return; }
	if (b.ptr_surf && menu_owns(b.ptr_surf)) { menu_scroll(wl_fixed_to_double(v)); return; }
	if (!is_bar(b.ptr_surf)) return;
	if (b.hover == HIT_SOUND) qs_scroll(wl_fixed_to_double(v));
	else if (b.hover >= HIT_DESK && b.hover < HIT_DESK + desks_n()) desks_go(desks_current() + (v > 0 ? 1 : -1));
	else if (b.hover >= HIT_TRAY) {
		layout();
		tray_scroll(b.hover - HIT_TRAY, wl_fixed_to_double(v));
	} else if (is_task(b.hover)) {
		struct layout l = layout();
		int first = l.first + (v > 0 ? 1 : -1);
		if (first >= 0 && first + l.count <= nent) { first_task = first; draw(); }
	}
}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_axis_source(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {}
static void p_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener p_listener = {
	.enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button,
	.axis = p_axis, .frame = p_frame, .axis_source = p_axis_source,
	.axis_stop = p_axis_stop, .axis_discrete = p_axis_discrete,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !b.ptr) {
		b.ptr = wl_seat_get_pointer(s);
		wl_pointer_add_listener(b.ptr, &p_listener, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !b.kbd) {
		b.kbd = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(b.kbd, &menu_kbd_listener, NULL);
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

/* ---------- layer surface ---------- */

static void ls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial,
		uint32_t w, uint32_t h) {
	struct bout *o = d;
	zwlr_layer_surface_v1_ack_configure(s, serial);
	o->w = w ? w : BAR_H; o->h = h ? h : BAR_H;
	o->configured = true;
	if (!b.surf || b.surf == o->surf || b.w <= 0) set_active(o);
	draw_one(o);
}
/* drop the bar surface of o, keep the output */
static void bar_surface_destroy(struct bout *o) {
	if (!o->surf) return;
	if (o->frame) wl_callback_destroy(o->frame);
	o->frame = NULL;
	if (b.ptr_surf == o->surf) b.ptr_surf = NULL;
	session_surface(o->surf, true);
	zwlr_layer_surface_v1_destroy(o->lsurf);
	hidpi_del(o->surf);
	wl_surface_destroy(o->surf);
	shm_bufs_free(o->bufs);
	bool was_active = b.surf == o->surf;
	o->surf = NULL;
	o->lsurf = NULL;
	o->configured = o->dirty = false;
	o->w = o->h = 0;
	if (was_active) {
		b.surf = NULL;
		b.active_output = NULL;
		for (int i = 0; i < nout; i++) if (outs[i].surf) { set_active(&outs[i]); session_surface(outs[i].surf, false); break; }
		/* popups were on the active monitor: close them so nothing dangles */
		panel_close(); menu_close(); qs_close(); tray_menu_close();
	}
}
static void bar_destroy(struct bout *o) {
	bar_surface_destroy(o);
	if (o->out) { wins_forget_output(o->out); wl_output_release(o->out); }
	/* slots never move: listeners and frame callbacks hold their address */
	memset(o, 0, sizeof(*o));
}
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *s) {
	/* the compositor closes our bar when its monitor is unplugged */
	bar_surface_destroy(d);
}
static const struct zwlr_layer_surface_v1_listener ls_listener = {
	.configure = ls_configure, .closed = ls_closed,
};

static void bar_create(struct bout *o);
static bool desk_ready;

static void o_geometry(void *d, struct wl_output *w, int32_t x, int32_t y, int32_t pw, int32_t ph,
		int32_t sp, const char *make, const char *model, int32_t tr) {
	struct bout *o = d; o->ox = x; o->oy = y;
}
static void o_mode(void *d, struct wl_output *w, uint32_t f, int32_t wd, int32_t h, int32_t r) {}
static void o_done(void *d, struct wl_output *w) {
	struct bout *o = d;
	o->done = true;
	bars_sync(false);
}
static void o_scale(void *d, struct wl_output *w, int32_t f) {}
static void o_name(void *d, struct wl_output *w, const char *n) {
	struct bout *o = d; snprintf(o->conn, sizeof(o->conn), "%s", n);
}
static void o_desc(void *d, struct wl_output *w, const char *n) {}
static const struct wl_output_listener o_listener = {
	.geometry = o_geometry, .mode = o_mode, .done = o_done, .scale = o_scale,
	.name = o_name, .description = o_desc,
};

/* The main display: xde.conf "primary", else the one at 0,0, else the first. */
static struct bout *main_output(void) {
	char prim[64];
	themefile_conf_get(b.conf, "primary", prim, sizeof(prim), "");
	struct bout *first = NULL, *origin = NULL;
	for (int i = 0; i < nout; i++) {
		struct bout *o = &outs[i];
		if (!o->out || !o->done) continue;
		if (prim[0] && !strcmp(o->conn, prim)) return o;
		if (!first) first = o;
		if (!origin && o->ox == 0 && o->oy == 0) origin = o;
	}
	return origin ? origin : first;
}

/* Create or drop bars so they match "screens" and "position". rebuild
 * recreates every bar (the edge or size changed). */
void bars_sync(bool rebuild) {
	static int built_pos = -1, built_hide = -1;
	if (!b.ls) return;
	if (built_pos != bar_pos || built_hide != bar_autohide) rebuild = built_pos >= 0;
	built_pos = bar_pos;
	built_hide = bar_autohide;
	if (rebuild) for (int i = 0; i < nout; i++) bar_surface_destroy(&outs[i]);
	struct bout *mainout = bar_main_only ? main_output() : NULL;
	for (int i = 0; i < nout; i++) {
		struct bout *o = &outs[i];
		if (!o->out || !o->done) continue;
		bool want = !bar_main_only || o == mainout;
		if (want && !o->surf) bar_create(o);
		else if (!want && o->surf) bar_surface_destroy(o);
	}
	draw();
}

/* Anchor a popup on the bar side: corner = right/bottom end where the status
 * icons live (quick settings, calendar, tray); otherwise next to Start. */
void popup_anchor(struct zwlr_layer_surface_v1 *ls, bool corner) {
	static const uint32_t edge[] = { ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT };
	uint32_t a = edge[bar_pos];
	if (corner) a |= bar_vertical ? ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM : ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
	else if (bar_align) a |= bar_vertical ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
	zwlr_layer_surface_v1_set_anchor(ls, a);
	bar_margin(ls, 6, 6, 6, 6);
	bars_reveal();
}
void bar_margin(struct zwlr_layer_surface_v1 *ls, int top, int right, int bottom, int left) {
	/* an auto hidden bar reserves no space: keep popups clear of it */
	int add = bar_autohide ? BAR_H : 0;
	if (bar_pos == 0) bottom += add;
	else if (bar_pos == 1) top += add;
	else if (bar_pos == 2) left += add;
	else right += add;
	zwlr_layer_surface_v1_set_margin(ls, top, right, bottom, left);
}
static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface,
		uint32_t ver) {
	hidpi_global(r, name, iface);
	if (!strcmp(iface, wl_compositor_interface.name))
		b.comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name))
		b.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !b.seat) {
		b.seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
		wl_seat_add_listener(b.seat, &seat_listener, NULL);
	} else if (!strcmp(iface, wp_viewporter_interface.name))
		b.vp = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
	else if (!strcmp(iface, wl_subcompositor_interface.name))
		b.subcomp = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
	else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
		b.ls = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
	else if (!strcmp(iface, wl_output_interface.name)) {
		struct bout *o = NULL;
		for (int i = 0; i < nout && !o; i++) if (!outs[i].out) o = &outs[i];
		if (!o && nout < MAXOUT) o = &outs[nout++];
		if (!o) return;
		o->name = name;
		o->out = wl_registry_bind(r, name, &wl_output_interface, ver < 4 ? ver : 4);
		wl_output_add_listener(o->out, &o_listener, o);
		/* the bar appears on wl_output.done, once name and position are known */
		if (desk_ready) desktop_output_add(name, wl_registry_bind(r, name, &wl_output_interface, ver < 3 ? ver : 3));
	} else if (!strcmp(iface, "ext_workspace_manager_v1")) {
		desks_bind(r, name);
	} else if (!strcmp(iface, "zwp_idle_inhibit_manager_v1")) {
		session_bind_inhibit(r, name);
	} else if (!strcmp(iface, "ext_data_control_manager_v1")) {
		clip_bind(r, name, ver);
	} else if (!strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name)) {
		b.ftl = wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface,
			ver < 3 ? ver : 3);
		zwlr_foreign_toplevel_manager_v1_add_listener(b.ftl, &m_listener, NULL);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {
	desktop_output_remove(name);
	for (int i = 0; i < nout; i++)
		if (outs[i].out && outs[i].name == name) { bar_destroy(&outs[i]); bars_sync(false); return; }
}
static const struct wl_registry_listener reg_listener = {
	.global = reg_global, .global_remove = reg_remove,
};

static int arm_clock(int fd) {
	/* Fire exactly at the next minute boundary; CANCEL_ON_SET catches clock jumps. */
	struct timespec now;
	clock_gettime(CLOCK_REALTIME, &now);
	struct itimerspec it = { .it_value = { .tv_sec = now.tv_sec - now.tv_sec % 60 + 60 } };
	return timerfd_settime(fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &it, NULL);
}

static void bar_create(struct bout *o) {
	if (o->surf) return;
	static const uint32_t anchors[] = {
		ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT | ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM };
	o->surf = wl_compositor_create_surface(b.comp);
	hidpi_add(o->surf, rescale, o);
	o->lsurf = zwlr_layer_shell_v1_get_layer_surface(b.ls, o->surf, o->out,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-bar");
	zwlr_layer_surface_v1_add_listener(o->lsurf, &ls_listener, o);
	if (bar_vertical) zwlr_layer_surface_v1_set_size(o->lsurf, BAR_H, 0);
	else zwlr_layer_surface_v1_set_size(o->lsurf, 0, BAR_H);
	zwlr_layer_surface_v1_set_anchor(o->lsurf, anchors[bar_pos]);
	zwlr_layer_surface_v1_set_exclusive_zone(o->lsurf, bar_autohide ? 0 : BAR_H);
	o->hidden = false;
	wl_surface_commit(o->surf);
	session_surface(o->surf, false);
	if (bar_autohide) hide_arm(1500);
}

int main(void) {
	b.datadir = getenv("XDE_DATA_DIR");
	if (!b.datadir) b.datadir = XDE_DATADIR;
	themefile_paths(b.confdir, sizeof(b.confdir), b.conf, sizeof(b.conf));
	mkdir(b.confdir, 0755);
	snprintf(b.bar_conf, sizeof(b.bar_conf), "%s/bar.conf", b.confdir);
	bar_load();
	themefile_load(&b.theme, b.conf, b.datadir);
	icons_set_theme(b.conf);
	b.font = paint_font("pixelsize=13");
	b.font_big = paint_font("pixelsize=15:weight=semibold");
	update_clock();

	b.dpy = wl_display_connect(NULL);
	if (!b.dpy) { fprintf(stderr, "xde-bar: no wayland display\n"); return 1; }
	struct wl_registry *reg = wl_display_get_registry(b.dpy);
	wl_registry_add_listener(reg, &reg_listener, NULL);
	wl_display_roundtrip(b.dpy);
	if (!b.comp || !b.shm || !b.ls) { fprintf(stderr, "xde-bar: missing globals\n"); return 1; }

	wl_display_roundtrip(b.dpy); /* wl_output name/geometry/done */
	bars_sync(false);
	/* desktop icons + right click menu; XDE_NO_DESKTOP=1 turns them off */
	const char *nodesk = getenv("XDE_NO_DESKTOP");
	if (b.vp && b.subcomp && !(nodesk && *nodesk == '1')) {
		desktop_init();
		desk_ready = true;
		for (int i = 0; i < nout; i++)
			if (outs[i].out) desktop_output_add(outs[i].name, wl_registry_bind(reg, outs[i].name, &wl_output_interface, 3));
	}

	int tfd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
	arm_clock(tfd);
	int ifd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	inotify_add_watch(ifd, b.confdir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);

	notify_init();
	tray_init(notify_bus());
	net_init();
	bt_init(net_bus());
	audio_init();
	/* control fifo: the compositor writes "vol up|down|mute" for the volume keys */
	char ctl[512];
	const char *rt = getenv("XDG_RUNTIME_DIR");
	snprintf(ctl, sizeof(ctl), "%s/xde-bar.ctl", rt ? rt : "/tmp");
	unlink(ctl);
	mkfifo(ctl, 0600);
	int cfd = open(ctl, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	hide_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (bar_autohide) hide_arm(1500);
	clip_init();
	session_init(); /* last: programs that start at login find the tray and the bus names */
	struct pollfd fds[12 + SESSION_FDS] = {
		{ .fd = wl_display_get_fd(b.dpy), .events = POLLIN },
		{ .fd = tfd, .events = POLLIN },
		{ .fd = ifd, .events = POLLIN },
	};
	for (;;) {
		while (wl_display_prepare_read(b.dpy) != 0) wl_display_dispatch_pending(b.dpy);
		if (wl_display_flush(b.dpy) < 0 && errno != EAGAIN) break;
		int to = notify_pollfds(&fds[3]);
		audio_pollfd(&fds[5]);
		qs_pollfd(&fds[6]);
		fds[7] = (struct pollfd){ .fd = cfd, .events = POLLIN };
		net_pollfd(&fds[8]);
		fds[9] = (struct pollfd){ .fd = desk_ready ? desktop_fd() : -1, .events = POLLIN };
		fds[10] = (struct pollfd){ .fd = hide_fd, .events = POLLIN };
		clip_pollfd(&fds[11]);
		session_pollfds(&fds[12]);
		if (poll(fds, 12 + SESSION_FDS, to) < 0) {
			wl_display_cancel_read(b.dpy);
			if (errno == EINTR) continue;
			break;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(b.dpy) < 0) break;
		} else {
			wl_display_cancel_read(b.dpy);
		}
		if (fds[0].revents & (POLLERR | POLLHUP)) break;
		if (wl_display_dispatch_pending(b.dpy) < 0) break;
		if (fds[1].revents & POLLIN) {
			uint64_t n;
			(void)!read(tfd, &n, sizeof(n));
			arm_clock(tfd);
			update_clock();
			if (panel_current() == CALENDAR) panel_redraw();
			draw();
		}
		if (fds[2].revents & POLLIN) {
			char ev[4096];
			bool hit = false, barhit = false;
			ssize_t n;
			while ((n = read(ifd, ev, sizeof(ev))) > 0) {
				for (char *p = ev; p < ev + n;) {
					struct inotify_event *ie = (struct inotify_event *)p;
					if (ie->len && !strcmp(ie->name, "xde.conf")) hit = true;
					if (ie->len && !strcmp(ie->name, "bar.conf")) barhit = true;
					p += sizeof(*ie) + ie->len;
				}
			}
			if (barhit || hit) {
				/* Settings changed the edge, screens or main display */
				bar_load();
				bars_sync(false);
			}
			if (hit) {
				clip_reload();
				themefile_load(&b.theme, b.conf, b.datadir);
				if (icons_set_theme(b.conf)) publish_icons();
				draw();
				if (desk_ready) desktop_redraw();
				menu_redraw();
				notify_redraw();
				qs_redraw();
				tray_redraw();
				panel_redraw();
			}
		}
		notify_dispatch(&fds[3]);
		audio_dispatch(&fds[5]);
		qs_dispatch(&fds[6]);
		net_dispatch(&fds[8]);
		bt_after_dispatch();
		session_dispatch(&fds[12]);
		if (fds[9].revents & POLLIN) desktop_dispatch();
		clip_dispatch(&fds[11]);
		if (fds[10].revents & POLLIN) {
			uint64_t n;
			(void)!read(hide_fd, &n, sizeof(n));
			hide_tick();
		}
		if (fds[7].revents & POLLIN) {
			char cbuf[256];
			ssize_t k = read(cfd, cbuf, sizeof(cbuf) - 1);
			if (k > 0) {
				cbuf[k] = 0;
				char *lsv;
				for (char *line = strtok_r(cbuf, "\n", &lsv); line; line = strtok_r(NULL, "\n", &lsv))
					if (!strncmp(line, "geom ", 5)) { /* test hook */
						FILE *gf = fopen(line + 5, "w");
						if (gf) {
							struct layout l = layout();
							for (int m = 0; m < MODULES; m++)
								fprintf(gf, "module\t%s\t%d\t%d\n", keys[m], l.x[m] + l.w[m] / 2, l.w[m]);
							panel_dump(gf);
							int part = audio_ok() ? SOUND : net_ok() ? NETWORK : BLUETOOTH;
							fprintf(gf, "qs\t%d\t%d\nvol\t%.2f\t%d\nsinks\t%d\t%d\n",
								l.x[part] + l.w[part] / 2, b.h / 2, audio_volume(), audio_muted(),
								audio_nsinks(), audio_default());
							fprintf(gf, "mic\t%d\t%d\t%.2f\t%d\n", audio_n(AK_SOURCE), audio_default_of(AK_SOURCE),
								audio_vol_of(AK_SOURCE, audio_default_of(AK_SOURCE)), audio_mute_of(AK_SOURCE, audio_default_of(AK_SOURCE)));
							for (int i = 0; i < audio_n(AK_STREAM); i++)
								fprintf(gf, "app\t%d\t%s\t%.2f\t%d\n", i, audio_node(AK_STREAM, i)->name,
									audio_vol_of(AK_STREAM, i), audio_mute_of(AK_STREAM, i));
							tray_dump(gf, tray_x0(), b.h / 2);
							taskmenu_dump(gf);
							qs_dump(gf);
							session_dump(gf);
							clip_dump(gf);
							fprintf(gf, "taskbar\t%d\t%d\t%d\t%d\t%d\n", bar_autohide, bar_transparent,
								bar_opacity, bar_locked, nent);
							for (int i = 0; i < nout; i++)
								if (outs[i].surf) fprintf(gf, "barsurf\t%s\t%d\t%d\t%d\n", outs[i].conn,
									outs[i].w, outs[i].h, outs[i].hidden);
							for (int i = 0; i < nent; i++) {
								int along = l.x[TASKS] + (i - l.first) * (TILE + GAP) + TILE / 2;
								fprintf(gf, "ent\t%d\t%d\t%d\t%s\n", i, along, ents[i].pin,
									ents[i].win >= 0 && b.wins[ents[i].win].app_id ? b.wins[ents[i].win].app_id : "-");
							}
							if (desk_ready) desktop_dump(gf);
							fprintf(gf, "net\t%d\t%d\t%d\t%d\t%d\t%d\n", net_ok(), net_kind(),
								net_wifi_enabled(), net_naps(), net_nvpn(), net_strength());
							for (int i = 0; i < net_naps(); i++)
								fprintf(gf, "ap\t%d\t%s\t%d\t%d\t%d\t%d\n", i, net_ap(i)->ssid,
									net_ap(i)->strength, net_ap(i)->secure, net_ap(i)->active, net_ap(i)->saved);
							for (int i = 0; i < net_nvpn(); i++)
								fprintf(gf, "vpn\t%d\t%s\t%d\n", i, net_vpn(i)->id, net_vpn(i)->active[0] != 0);
							fprintf(gf, "bt\t%d\t%d\t%d\t%d\t%d\t%u\n", bt_ok(), bt_powered(),
								bt_discovering(), bt_ndev(), bt_req(), bt_req_passkey());
							for (int i = 0; i < bt_ndev(); i++)
								fprintf(gf, "btdev\t%d\t%s\t%d\t%d\t%d\n", i, bt_dev(i)->name,
									bt_dev(i)->paired, bt_dev(i)->connected, bt_dev(i)->busy);
							fclose(gf);
						}
					} else if (!strcmp(line, "start")) { panel_close(); taskmenu_close(); if (qs_is_open()) qs_close(); menu_toggle(); bars_reveal(); }
					else if (!strcmp(line, "clipclear")) clip_clear();
					else if (!strcmp(line, "clip")) { if (menu_is_open()) menu_close(); qs_close(); panel_close(); clip_toggle(); bars_reveal(); }
					else if (!strcmp(line, "qs")) { if (menu_is_open()) menu_close(); qs_toggle(); bars_reveal(); }
					else if (!session_command(line)) qs_command(line);
			}
		}
	}
	return 0;
}
