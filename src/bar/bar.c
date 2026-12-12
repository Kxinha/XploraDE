/* xde-bar: Win11 style taskbar for Xplora DE.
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

/* ---------- layout ---------- */

static int items_x0(void) {
	int n = 1 + b.nwin;
	int total = n * TILE + (n - 1) * GAP;
	return (b.w - total) / 2;
}

static int clock_w(void) {
	int a = paint_text_width(b.font, b.clock_l1), c = paint_text_width(b.font, b.clock_l2);
	return (a > c ? a : c) + 24;
}

/* quick settings button (speaker) sits left of the clock */
static bool qs_shown(void) { return audio_ok() || net_ok() || bt_ok(); }
static int qs_x(void) { return b.w - clock_w() - 8 - GAP - qs_button_w(); }
/* tray icons sit left of the speaker */
static int tray_x0(void) {
	return (qs_shown() ? qs_x() - GAP : qs_x() + qs_button_w()) - tray_count() * TRAY_W;
}

static int item_at(double x, double y) {
	if (y < 0 || y >= b.h) return -1;
	int x0 = items_x0(), top = (b.h - TILE) / 2;
	if (y >= top && y < top + TILE) {
		for (int i = 0; i <= b.nwin; i++) {
			int ix = x0 + i * (TILE + GAP);
			if (x >= ix && x < ix + TILE) return i;
		}
	}
	if (y >= top && y < top + TILE && x >= tray_x0() && x < tray_x0() + tray_count() * TRAY_W)
		return 3000 + (int)(x - tray_x0()) / TRAY_W;
	if (qs_shown() && x >= qs_x() && x < qs_x() + qs_button_w() && y >= top && y < top + TILE) return 2000;
	if (x >= b.w - clock_w() - 8) return 1000;
	return -1;
}

uint32_t tile_color(const char *s) {
	static const uint32_t pal[] = { 0xff0067c0, 0xff8a3ffc, 0xff107c10, 0xffc239b3,
		0xffca5010, 0xff038387, 0xff5c2e91, 0xffb4009e };
	uint32_t hsh = 5381;
	for (; s && *s; s++) hsh = hsh * 33 + (unsigned char)*s;
	return pal[hsh % (sizeof(pal) / sizeof(pal[0]))];
}

/* ---------- drawing ---------- */

static void draw_start(struct canvas *c, int x, int y) {
	/* Xplora DE mark: an accent diamond with a light X cut through it.
	 * Deliberately not the Windows logo. */
	float cx = x + TILE / 2.0f, cy = y + TILE / 2.0f, r = 11;
	uint32_t acc = b.theme.accent;
	for (int j = y; j < y + TILE; j++) {
		for (int i = x; i < x + TILE; i++) {
			float cov = 0;
			for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) {
				float fx = i + (sx + 0.5f) / 4 - cx, fy = j + (sy + 0.5f) / 4 - cy;
				if ((fx < 0 ? -fx : fx) + (fy < 0 ? -fy : fy) <= r) cov += 1.0f / 16;
			}
			if (cov > 0) c->px[j * c->w + i] = over(premul(acc, cov), c->px[j * c->w + i]);
		}
	}
	float d = 4.2f;
	paint_line(c, cx - d, cy - d, cx + d, cy + d, 2.2f, 0xffffffff);
	paint_line(c, cx - d, cy + d, cx + d, cy - d, 2.2f, 0xffffffff);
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

static void draw_app(struct canvas *c, struct win *w, int x, int y) {
	/* Last dotted component reads best (org.kde.dolphin -> dolphin). */
	const char *id = w->app_id && *w->app_id ? w->app_id : (w->title ? w->title : "?");
	draw_letter_tile(c, x + 8, y + 8, 24, id);
	/* Indicator pill: long accent when active, short grey when just open. */
	int pw = w->activated ? 16 : 6;
	paint_rrect(c, x + (TILE - pw) / 2, y + TILE - 3, pw, 3, 1.5f,
		w->activated ? b.theme.accent : b.theme.indicator);
}

static void update_clock(void) {
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	strftime(b.clock_l1, sizeof(b.clock_l1), "%H:%M", &tm);
	strftime(b.clock_l2, sizeof(b.clock_l2), "%d/%m/%Y", &tm);
}

/* One taskbar per monitor (Win11 default: every taskbar lists every window).
 * b.surf/b.w/b.h always describe the "active" bar, the one the pointer was
 * last on; popups (menu, quick settings, tray) open on that monitor. */
#define MAXOUT 8
struct bout {
	uint32_t name;
	struct wl_output *out;
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *lsurf;
	struct buf bufs[2];
	int w, h;
	bool configured, frame_pending, dirty;
};
static struct bout outs[MAXOUT];
static int nout;

static bool is_bar(struct wl_surface *s) {
	for (int i = 0; i < nout; i++) if (s && outs[i].surf == s) return true;
	return false;
}
static void set_active(struct bout *o) {
	b.surf = o->surf;
	if (o->w > 0) { b.w = o->w; b.h = o->h; }
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener frame_listener = { .done = frame_done };

static void draw_one(struct bout *o) {
	if (!o->configured || o->w <= 0) return;
	if (o->frame_pending) { o->dirty = true; return; }
	struct buf *x = shm_buf(o->bufs, o->w, o->h);
	if (!x) { o->dirty = true; return; }
	/* layout helpers read b.w/b.h and the hover state: point them at this bar */
	int sw = b.w, sh = b.h, shov = b.hover, spr = b.press;
	b.w = o->w; b.h = o->h;
	if (o->surf != b.surf) b.hover = b.press = -1;
	struct canvas c = { x->px, b.w, b.h };
	paint_fill(&c, 0, 0, b.w, b.h, premul(b.theme.bar_bg, 1));
	paint_fill(&c, 0, 0, b.w, 1, premul(b.theme.bar_border, 1));
	int x0 = items_x0(), top = (b.h - TILE) / 2;
	for (int i = 0; i <= b.nwin; i++) {
		int ix = x0 + i * (TILE + GAP);
		struct win *w = i ? &b.wins[i - 1] : NULL;
		uint32_t bg = 0;
		if (b.press == i && b.hover == i) bg = b.theme.bar_press;
		else if (b.hover == i || (w && w->activated)) bg = b.theme.bar_hover;
		if (bg) paint_rrect(&c, ix, top, TILE, TILE, 4, bg);
		if (i == 0) draw_start(&c, ix, top);
		else draw_app(&c, w, ix, top);
	}
	if (qs_shown()) {
		int qx = qs_x(), gx = qx + 12;
		if (b.hover == 2000 || qs_is_open())
			paint_rrect(&c, qx, top, qs_button_w(), TILE, 4,
				b.press == 2000 ? b.theme.bar_press : b.theme.bar_hover);
		if (net_ok()) { draw_net_glyph(&c, gx, top + 12, b.theme.bar_fg); gx += 24; }
		if (audio_ok())
			draw_speaker(&c, gx, top + 12, 16, audio_volume(), audio_muted(), b.theme.bar_fg);
		if (!net_ok() && !audio_ok()) draw_bt_glyph(&c, gx + 3, top + 12, b.theme.bar_fg);
	}
	tray_draw(&c, tray_x0(), top, b.hover >= 3000 ? b.hover - 3000 : -1,
		b.press >= 3000 ? b.press - 3000 : -1);
	int cw = clock_w(), cx = b.w - cw - 8;
	if (b.hover == 1000) paint_rrect(&c, cx, top, cw, TILE, 4, b.theme.bar_hover);
	int asc = b.font ? b.font->ascent : 12;
	int w1 = paint_text_width(b.font, b.clock_l1), w2 = paint_text_width(b.font, b.clock_l2);
	paint_text(&c, b.font, b.clock_l1, cx + cw - 12 - w1, top + 4 + asc, b.w, b.theme.bar_fg);
	paint_text(&c, b.font, b.clock_l2, cx + cw - 12 - w2, top + 21 + asc, b.w, b.theme.bar_fg);

	b.w = sw; b.h = sh; b.hover = shov; b.press = spr;
	wl_surface_attach(o->surf, x->wl, 0, 0);
	wl_surface_damage_buffer(o->surf, 0, 0, o->w, o->h);
	struct wl_callback *cb = wl_surface_frame(o->surf);
	wl_callback_add_listener(cb, &frame_listener, o);
	o->frame_pending = true;
	wl_surface_commit(o->surf);
	x->busy = true;
	o->dirty = false;
}

static void draw(void) {
	for (int i = 0; i < nout; i++) if (outs[i].surf) draw_one(&outs[i]);
}

void draw_bar(void) { draw(); }

static void frame_done(void *data, struct wl_callback *cb, uint32_t t) {
	struct bout *o = data;
	wl_callback_destroy(cb);
	o->frame_pending = false;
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
	if (w) { free(w->app_id); w->app_id = strdup(s); }
}
static void t_out(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {}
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
	w->activated = w->pending_activated;
	w->minimized = w->pending_minimized;
	draw();
}
static void t_closed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {
	struct win *w = win_of(h);
	if (w) {
		free(w->title);
		free(w->app_id);
		int i = w - b.wins;
		memmove(&b.wins[i], &b.wins[i + 1], (b.nwin - i - 1) * sizeof(struct win));
		b.nwin--;
		b.hover = b.press = -1;
	}
	zwlr_foreign_toplevel_handle_v1_destroy(h);
	draw();
}
static void t_parent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h,
		struct zwlr_foreign_toplevel_handle_v1 *p) {}
static const struct zwlr_foreign_toplevel_handle_v1_listener t_listener = {
	.title = t_title, .app_id = t_app_id, .output_enter = t_out, .output_leave = t_out,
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

/* ---------- pointer ---------- */

static void set_hover(int i) {
	if (i != b.hover) { b.hover = i; draw(); }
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
			set_active(&outs[i]);
		}
	if (menu_owns(s)) { menu_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (notify_owns(s)) { notify_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (qs_owns(s)) { qs_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	if (tray_owns(s)) { tray_motion(wl_fixed_to_double(x), wl_fixed_to_double(y)); return; }
	b.px = wl_fixed_to_double(x); b.py = wl_fixed_to_double(y);
	set_hover(item_at(b.px, b.py));
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
	b.ptr_surf = NULL;
	if (menu_owns(s)) { menu_leave(); return; }
	if (notify_owns(s)) { notify_leave(); return; }
	if (qs_owns(s)) { qs_leave(); return; }
	if (tray_owns(s)) { tray_leave(); return; }
	b.press = -1;
	set_hover(-1);
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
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
	b.px = wl_fixed_to_double(x); b.py = wl_fixed_to_double(y);
	set_hover(item_at(b.px, b.py));
}
static void activate(int i) {
	if (i < 1 || i > b.nwin) return;
	struct win *w = &b.wins[i - 1];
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
	if (b.ptr_surf && tray_owns(b.ptr_surf)) {
		tray_button(pressed, button == BTN_RIGHT ? TRAY_RIGHT : button == BTN_MIDDLE ? TRAY_MIDDLE : TRAY_LEFT, t);
		return;
	}
	if (button != BTN_LEFT) {
		/* right and middle click only mean something on tray icons */
		int i = item_at(b.px, b.py);
		if ((button == BTN_RIGHT || button == BTN_MIDDLE) && i >= 3000 && is_bar(b.ptr_surf)) {
			if (pressed) b.press = i;
			else {
				if (b.press == i) tray_click(i - 3000, button == BTN_RIGHT ? TRAY_RIGHT : TRAY_MIDDLE,
					tray_x0() + (i - 3000) * TRAY_W + TRAY_W / 2);
				b.press = -1;
			}
			draw();
		}
		return;
	}
	if (b.ptr_surf && menu_owns(b.ptr_surf)) {
		menu_button(state == WL_POINTER_BUTTON_STATE_PRESSED);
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
	int i = item_at(b.px, b.py);
	if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
		b.press = i;
	} else {
		if (b.press == i && i == 2000) { if (tray_menu_open()) tray_menu_close(); qs_toggle(); }
		else if (b.press == i && i >= 3000)
			tray_click(i - 3000, TRAY_LEFT, tray_x0() + (i - 3000) * TRAY_W + TRAY_W / 2);
		else if (b.press == i && i == 0) { if (qs_is_open()) qs_close(); menu_toggle(); }
		else if (b.press == i) activate(i);
		b.press = -1;
	}
	draw();
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
	/* wheel over the speaker changes the volume, like Windows */
	if (a == WL_POINTER_AXIS_VERTICAL_SCROLL && is_bar(b.ptr_surf) && b.hover == 2000)
		qs_scroll(wl_fixed_to_double(v));
	else if (a == WL_POINTER_AXIS_VERTICAL_SCROLL && is_bar(b.ptr_surf) && b.hover >= 3000)
		tray_scroll(b.hover - 3000, wl_fixed_to_double(v));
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
	o->w = w; o->h = h ? h : BAR_H;
	o->configured = true;
	if (!b.surf || b.surf == o->surf || b.w <= 0) set_active(o);
	draw_one(o);
}
static void bar_destroy(struct bout *o) {
	if (b.ptr_surf == o->surf) b.ptr_surf = NULL;
	zwlr_layer_surface_v1_destroy(o->lsurf);
	wl_surface_destroy(o->surf);
	shm_bufs_free(o->bufs);
	if (o->out) wl_output_release(o->out);
	bool was_active = b.surf == o->surf;
	/* slots never move: listeners and frame callbacks hold their address */
	memset(o, 0, sizeof(*o));
	if (was_active) {
		b.surf = NULL;
		for (int i = 0; i < nout; i++) if (outs[i].surf) { set_active(&outs[i]); break; }
	}
	/* popups were on the active monitor: close them so nothing dangles */
	if (was_active) { menu_close(); qs_close(); tray_menu_close(); }
}
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *s) {
	/* the compositor closes our bar when its monitor is unplugged */
	bar_destroy(d);
}
static const struct zwlr_layer_surface_v1_listener ls_listener = {
	.configure = ls_configure, .closed = ls_closed,
};

static void bar_create(struct bout *o);
static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface,
		uint32_t ver) {
	if (!strcmp(iface, wl_compositor_interface.name))
		b.comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name))
		b.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !b.seat) {
		b.seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
		wl_seat_add_listener(b.seat, &seat_listener, NULL);
	} else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
		b.ls = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
	else if (!strcmp(iface, wl_output_interface.name)) {
		struct bout *o = NULL;
		for (int i = 0; i < nout && !o; i++) if (!outs[i].out) o = &outs[i];
		if (!o && nout < MAXOUT) o = &outs[nout++];
		if (!o) return;
		o->name = name;
		o->out = wl_registry_bind(r, name, &wl_output_interface, ver < 3 ? ver : 3);
		if (b.ls) bar_create(o);
	} else if (!strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name)) {
		b.ftl = wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface,
			ver < 3 ? ver : 3);
		zwlr_foreign_toplevel_manager_v1_add_listener(b.ftl, &m_listener, NULL);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {
	for (int i = 0; i < nout; i++)
		if (outs[i].out && outs[i].name == name) { bar_destroy(&outs[i]); draw(); return; }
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
	o->surf = wl_compositor_create_surface(b.comp);
	o->lsurf = zwlr_layer_shell_v1_get_layer_surface(b.ls, o->surf, o->out,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-bar");
	zwlr_layer_surface_v1_add_listener(o->lsurf, &ls_listener, o);
	zwlr_layer_surface_v1_set_size(o->lsurf, 0, BAR_H);
	zwlr_layer_surface_v1_set_anchor(o->lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_exclusive_zone(o->lsurf, BAR_H);
	wl_surface_commit(o->surf);
}

int main(void) {
	b.datadir = getenv("XDE_DATA_DIR");
	if (!b.datadir) b.datadir = XDE_DATADIR;
	themefile_paths(b.confdir, sizeof(b.confdir), b.conf, sizeof(b.conf));
	themefile_load(&b.theme, b.conf, b.datadir);
	b.font = paint_font(b.datadir, "pixelsize=12");
	b.font_big = paint_font(b.datadir, "pixelsize=15:weight=semibold");
	update_clock();

	b.dpy = wl_display_connect(NULL);
	if (!b.dpy) { fprintf(stderr, "xde-bar: no wayland display\n"); return 1; }
	struct wl_registry *reg = wl_display_get_registry(b.dpy);
	wl_registry_add_listener(reg, &reg_listener, NULL);
	wl_display_roundtrip(b.dpy);
	if (!b.comp || !b.shm || !b.ls) { fprintf(stderr, "xde-bar: missing globals\n"); return 1; }

	for (int i = 0; i < nout; i++) if (outs[i].out) bar_create(&outs[i]);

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
	struct pollfd fds[9] = {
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
		if (poll(fds, 9, to) < 0) {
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
			draw();
		}
		if (fds[2].revents & POLLIN) {
			char ev[4096];
			bool hit = false;
			ssize_t n;
			while ((n = read(ifd, ev, sizeof(ev))) > 0) {
				for (char *p = ev; p < ev + n;) {
					struct inotify_event *ie = (struct inotify_event *)p;
					if (ie->len && !strcmp(ie->name, "xde.conf")) hit = true;
					p += sizeof(*ie) + ie->len;
				}
			}
			if (hit) {
				themefile_load(&b.theme, b.conf, b.datadir);
				draw();
				menu_redraw();
				notify_redraw();
				qs_redraw();
				tray_redraw();
			}
		}
		notify_dispatch(&fds[3]);
		audio_dispatch(&fds[5]);
		qs_dispatch(&fds[6]);
		net_dispatch(&fds[8]);
		bt_after_dispatch();
		if (fds[7].revents & POLLIN) {
			char cbuf[256];
			ssize_t k = read(cfd, cbuf, sizeof(cbuf) - 1);
			if (k > 0) {
				cbuf[k] = 0;
				for (char *line = strtok(cbuf, "\n"); line; line = strtok(NULL, "\n"))
					if (!strncmp(line, "geom ", 5)) { /* test hook */
						FILE *gf = fopen(line + 5, "w");
						if (gf) {
							fprintf(gf, "qs\t%d\t%d\nvol\t%.2f\t%d\nsinks\t%d\t%d\n",
								qs_x() + TILE / 2, b.h / 2, audio_volume(), audio_muted(),
								audio_nsinks(), audio_default());
							tray_dump(gf, tray_x0(), b.h / 2);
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
					} else if (!strcmp(line, "start")) { if (qs_is_open()) qs_close(); menu_toggle(); }
					else if (!strcmp(line, "qs")) { if (menu_is_open()) menu_close(); qs_toggle(); }
					else qs_command(line);
			}
		}
	}
	return 0;
}
