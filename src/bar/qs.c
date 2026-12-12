/* Quick settings flyout (volume slider + output picker), volume OSD and the
 * speaker glyph used by the taskbar. Win11 look, pixman only. */
#define _GNU_SOURCE
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include "shell.h"
#include "audio.h"

#define QW 360
#define QPAD 20
#define ROW 40
#define SLIDER_Y 24
#define OSD_W 200
#define OSD_H 48

static struct {
	/* flyout */
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct buf bufs[2];
	bool configured, frame_pending, dirty;
	int h;
	double mx, my;
	int hover;          /* -2 mute btn, -3 slider, 0..n sink rows, -1 none */
	bool dragging;
	/* osd */
	struct wl_surface *osurf;
	struct zwlr_layer_surface_v1 *ols;
	struct buf obufs[2];
	bool oconfigured, oframe_pending, odirty;
	int otfd;
} q = { .hover = -1, .otfd = -1 };

/* ---------- glyph ---------- */

void draw_speaker(struct canvas *c, float x, float y, float s, float vol, bool muted,
		uint32_t color) {
	/* s = glyph height; body + cone as filled polygons, waves as arcs */
	float k = s / 16.0f;
	float bx = x, by = y + 5.5f * k;
	paint_fill(c, (int)(bx + 0.5f), (int)(by + 0.5f), (int)(3 * k + 0.5f), (int)(5 * k + 0.5f),
		premul(color, 1));
	for (int i = 0; i < (int)(5 * k + 0.5f); i++) {
		float t = i / (5 * k);
		float h0 = 5 * k + t * 9 * k;
		paint_fill(c, (int)(bx + 3 * k + i + 0.5f), (int)(y + 8 * k - h0 / 2 + 0.5f), 1,
			(int)(h0 + 0.5f), premul(color, 1));
	}
	float cx = x + 8.5f * k, cy = y + 8 * k;
	if (muted) {
		float d = 2.6f * k, ox = cx + 4.2f * k;
		paint_line(c, ox - d, cy - d, ox + d, cy + d, 1.2f * k, color);
		paint_line(c, ox - d, cy + d, ox + d, cy - d, 1.2f * k, color);
		return;
	}
	int waves = vol <= 0.001f ? 0 : vol < 0.34f ? 1 : vol < 0.67f ? 2 : 3;
	for (int w = 0; w < waves; w++) {
		float r = (2.5f + w * 2.6f) * k;
		for (int seg = 0; seg < 8; seg++) {
			float a0 = -0.85f + seg * 1.7f / 8, a1 = a0 + 1.7f / 8;
			paint_line(c, cx + r * cosf(a0), cy + r * sinf(a0), cx + r * cosf(a1),
				cy + r * sinf(a1), 1.1f * k, color);
		}
	}
}

/* ---------- flyout ---------- */

static int slider_x0(void) { return QPAD + 40; }
static int slider_x1(void) { return QW - QPAD - 44; }

static int flyout_h(void) {
	int n = audio_nsinks();
	return SLIDER_Y + 40 + 24 + 28 + n * ROW + 16;
}

static int qhit(double x, double y) {
	if (y >= SLIDER_Y && y < SLIDER_Y + 40) {
		if (x >= QPAD - 4 && x < QPAD + 36) return -2;
		if (x >= slider_x0() - 8 && x < slider_x1() + 8) return -3;
	}
	int ly = SLIDER_Y + 40 + 24 + 28;
	for (int i = 0; i < audio_nsinks(); i++) {
		if (y >= ly + i * ROW && y < ly + (i + 1) * ROW && x >= 8 && x < QW - 8) return i;
	}
	return -1;
}

static void qframe_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener qframe_listener = { .done = qframe_done };

static void qdraw(void) {
	if (!q.surf || !q.configured) return;
	if (q.frame_pending) { q.dirty = true; return; }
	struct buf *x = shm_buf(q.bufs, QW, q.h);
	if (!x) { q.dirty = true; return; }
	struct canvas c = { x->px, QW, q.h };
	const struct xde_theme *t = &b.theme;
	memset(c.px, 0, (size_t)QW * q.h * 4);
	paint_rrect(&c, 0, 0, QW, q.h, 8, t->menu_border);
	paint_rrect(&c, 1, 1, QW - 2, q.h - 2, 7, t->menu_bg);
	int asc = b.font ? b.font->ascent : 10;
	float vol = audio_volume();
	bool muted = audio_muted();
	/* mute button + slider + percent (Win11 quick settings volume row) */
	int sy = SLIDER_Y + 20;
	if (q.hover == -2) paint_rrect(&c, QPAD - 4, SLIDER_Y + 4, 36, 32, 4, t->menu_sel);
	draw_speaker(&c, QPAD + 4, sy - 8, 16, vol, muted, t->bar_fg);
	int x0 = slider_x0(), x1 = slider_x1();
	paint_rrect(&c, x0, sy - 2, x1 - x0, 4, 2, t->menu_field_border);
	int tx = x0 + (int)((x1 - x0) * vol + 0.5f);
	paint_rrect(&c, x0, sy - 2, tx - x0, 4, 2, t->accent);
	paint_rrect(&c, tx - 10, sy - 10, 20, 20, 10, t->menu_field_border);
	paint_rrect(&c, tx - 9, sy - 9, 18, 18, 9, t->menu_field);
	float inner = (q.hover == -3 || q.dragging) ? 7 : 5;
	paint_rrect(&c, tx - inner, sy - inner, 2 * inner, 2 * inner, inner, t->accent);
	char pct[8];
	snprintf(pct, sizeof(pct), "%d", (int)(vol * 100 + 0.5f));
	int pw = paint_text_width(b.font_big, pct);
	paint_text(&c, b.font_big, pct, QW - QPAD - pw, sy + (b.font_big ? b.font_big->ascent : 12) / 2 - 1,
		QW, t->bar_fg);
	/* outputs */
	int hy = SLIDER_Y + 40 + 24;
	paint_fill(&c, 1, hy - 12, QW - 2, 1, premul(t->menu_border, 1));
	paint_text(&c, b.font_big, "Saída de som", QPAD, hy + 14, QW, t->bar_fg);
	int ly = hy + 28, def = audio_default();
	for (int i = 0; i < audio_nsinks(); i++) {
		int ry = ly + i * ROW;
		if (q.hover == i) paint_rrect(&c, 8, ry + 2, QW - 16, ROW - 4, 4, t->menu_sel);
		/* radio */
		float rcx = QPAD + 8, rcy = ry + ROW / 2.0f;
		if (i == def) {
			paint_rrect(&c, rcx - 8, rcy - 8, 16, 16, 8, t->accent);
			paint_rrect(&c, rcx - 3.5f, rcy - 3.5f, 7, 7, 3.5f, t->menu_field);
		} else {
			paint_rrect(&c, rcx - 8, rcy - 8, 16, 16, 8, t->bar_fg2);
			paint_rrect(&c, rcx - 7, rcy - 7, 14, 14, 7, t->menu_bg);
		}
		paint_text(&c, b.font, audio_sink(i)->desc, QPAD + 28, ry + ROW / 2 + asc / 2 - 1,
			QW - QPAD, t->bar_fg);
	}
	wl_surface_attach(q.surf, x->wl, 0, 0);
	wl_surface_damage_buffer(q.surf, 0, 0, QW, q.h);
	struct wl_callback *cb = wl_surface_frame(q.surf);
	wl_callback_add_listener(cb, &qframe_listener, NULL);
	q.frame_pending = true;
	wl_surface_commit(q.surf);
	x->busy = true;
	q.dirty = false;
}

static void qframe_done(void *data, struct wl_callback *cb, uint32_t t) {
	wl_callback_destroy(cb);
	q.frame_pending = false;
	if (q.dirty) qdraw();
}

static void qls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial,
		uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(s, serial);
	q.configured = true;
	qdraw();
}
static void qls_closed(void *d, struct zwlr_layer_surface_v1 *s) { qs_close(); }
static const struct zwlr_layer_surface_v1_listener qls_listener = {
	.configure = qls_configure, .closed = qls_closed,
};

bool qs_is_open(void) { return q.surf != NULL; }
bool qs_owns(struct wl_surface *s) { return s && s == q.surf; }

void qs_close(void) {
	if (!q.surf) return;
	if (b.ptr_surf == q.surf) b.ptr_surf = NULL;
	zwlr_layer_surface_v1_destroy(q.ls);
	wl_surface_destroy(q.surf);
	q.surf = NULL;
	q.ls = NULL;
	shm_bufs_free(q.bufs);
	q.bufs[0].busy = q.bufs[1].busy = false;
	q.dragging = false;
	q.hover = -1;
	draw_bar();
}

static void qs_resize(void) {
	int h = flyout_h();
	if (h == q.h) { qdraw(); return; }
	q.h = h;
	zwlr_layer_surface_v1_set_size(q.ls, QW, h);
	q.configured = false;
	wl_surface_commit(q.surf);
}

void qs_toggle(void) {
	if (q.surf) { qs_close(); return; }
	if (menu_is_open()) menu_close();
	q.surf = wl_compositor_create_surface(b.comp);
	q.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, q.surf, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-quicksettings");
	zwlr_layer_surface_v1_add_listener(q.ls, &qls_listener, NULL);
	zwlr_layer_surface_v1_set_anchor(q.ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_margin(q.ls, 0, 12, 12, 0);
	/* on-demand keyboard: the compositor focuses it, focus loss closes it */
	zwlr_layer_surface_v1_set_keyboard_interactivity(q.ls,
		ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	q.h = 0;
	q.configured = q.frame_pending = q.dirty = false;
	qs_resize();
	draw_bar();
}

static void slide_to(double x) {
	float v = (float)((x - slider_x0()) / (slider_x1() - slider_x0()));
	v = v < 0 ? 0 : v > 1 ? 1 : v;
	audio_set_volume(roundf(v * 100) / 100);
}

void qs_motion(double x, double y) {
	q.mx = x; q.my = y;
	if (q.dragging) { slide_to(x); return; }
	int h = qhit(x, y);
	if (h != q.hover) { q.hover = h; qdraw(); }
}
void qs_leave(void) {
	q.dragging = false;
	if (q.hover != -1) { q.hover = -1; qdraw(); }
}
void qs_button(bool pressed) {
	int h = qhit(q.mx, q.my);
	if (pressed) {
		if (h == -3) { q.dragging = true; slide_to(q.mx); }
		else if (h == -2) audio_set_mute(!audio_muted());
		else if (h >= 0) audio_set_default(h);
		return;
	}
	q.dragging = false;
	qdraw();
}
void qs_key_escape(void) { qs_close(); }

/* ---------- OSD ---------- */

static void oframe_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener oframe_listener = { .done = oframe_done };

static void odraw(void) {
	if (!q.osurf || !q.oconfigured) return;
	if (q.oframe_pending) { q.odirty = true; return; }
	struct buf *x = shm_buf(q.obufs, OSD_W, OSD_H);
	if (!x) { q.odirty = true; return; }
	struct canvas c = { x->px, OSD_W, OSD_H };
	const struct xde_theme *t = &b.theme;
	memset(c.px, 0, (size_t)OSD_W * OSD_H * 4);
	paint_rrect(&c, 0, 0, OSD_W, OSD_H, OSD_H / 2.0f, t->menu_border);
	paint_rrect(&c, 1, 1, OSD_W - 2, OSD_H - 2, OSD_H / 2.0f - 1, t->menu_bg);
	float vol = audio_volume();
	bool muted = audio_muted();
	draw_speaker(&c, 18, OSD_H / 2.0f - 8, 16, vol, muted, t->bar_fg);
	int x0 = 48, x1 = OSD_W - 48, cy = OSD_H / 2;
	paint_rrect(&c, x0, cy - 2, x1 - x0, 4, 2, t->menu_field_border);
	if (!muted) paint_rrect(&c, x0, cy - 2, (int)((x1 - x0) * vol + 0.5f), 4, 2, t->accent);
	char pct[8];
	snprintf(pct, sizeof(pct), "%d", (int)(vol * 100 + 0.5f));
	int pw = paint_text_width(b.font, pct);
	paint_text(&c, b.font, pct, OSD_W - 20 - pw, cy + (b.font ? b.font->ascent : 10) / 2 - 1,
		OSD_W, t->bar_fg);
	wl_surface_attach(q.osurf, x->wl, 0, 0);
	wl_surface_damage_buffer(q.osurf, 0, 0, OSD_W, OSD_H);
	struct wl_callback *cb = wl_surface_frame(q.osurf);
	wl_callback_add_listener(cb, &oframe_listener, NULL);
	q.oframe_pending = true;
	wl_surface_commit(q.osurf);
	x->busy = true;
	q.odirty = false;
}

static void oframe_done(void *data, struct wl_callback *cb, uint32_t t) {
	wl_callback_destroy(cb);
	q.oframe_pending = false;
	if (q.odirty) odraw();
}

static void ols_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial,
		uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(s, serial);
	q.oconfigured = true;
	odraw();
}
static void osd_hide(void) {
	if (!q.osurf) return;
	zwlr_layer_surface_v1_destroy(q.ols);
	wl_surface_destroy(q.osurf);
	q.osurf = NULL;
	shm_bufs_free(q.obufs);
	q.obufs[0].busy = q.obufs[1].busy = false;
}
static void ols_closed(void *d, struct zwlr_layer_surface_v1 *s) { osd_hide(); }
static const struct zwlr_layer_surface_v1_listener ols_listener = {
	.configure = ols_configure, .closed = ols_closed,
};

static void osd_show(void) {
	if (q.otfd < 0) q.otfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (!q.osurf && !q.surf) { /* the open flyout already shows the level */
		q.osurf = wl_compositor_create_surface(b.comp);
		/* empty input region: the OSD never eats clicks */
		struct wl_region *r = wl_compositor_create_region(b.comp);
		wl_surface_set_input_region(q.osurf, r);
		wl_region_destroy(r);
		q.ols = zwlr_layer_shell_v1_get_layer_surface(b.ls, q.osurf, NULL,
			ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "xde-osd");
		zwlr_layer_surface_v1_add_listener(q.ols, &ols_listener, NULL);
		zwlr_layer_surface_v1_set_size(q.ols, OSD_W, OSD_H);
		zwlr_layer_surface_v1_set_anchor(q.ols, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
		zwlr_layer_surface_v1_set_margin(q.ols, 0, 0, 24, 0);
		q.oconfigured = q.oframe_pending = q.odirty = false;
		wl_surface_commit(q.osurf);
	}
	struct itimerspec it = { .it_value = { .tv_sec = 1, .tv_nsec = 500000000 } };
	timerfd_settime(q.otfd, 0, &it, NULL);
}

/* ---------- events ---------- */

void audio_changed(void) {
	if (q.surf) qs_resize();
	if (q.osurf) odraw();
	draw_bar();
}

/* "vol up|down|mute" from the compositor's volume keys (ctl fifo) */
void qs_command(const char *cmd) {
	if (!audio_ok()) return;
	float v = audio_volume();
	if (!strncmp(cmd, "vol up", 6)) audio_set_volume(roundf(v * 50 + 1) / 50);
	else if (!strncmp(cmd, "vol down", 8)) audio_set_volume(roundf(v * 50 - 1) / 50);
	else if (!strncmp(cmd, "mute", 4)) audio_set_mute(!audio_muted());
	else return;
	osd_show();
}

void qs_scroll(double delta) {
	if (!audio_ok()) return;
	float v = audio_volume();
	audio_set_volume(roundf(v * 50 + (delta < 0 ? 1 : -1)) / 50);
}

void qs_pollfd(struct pollfd *p) {
	*p = (struct pollfd){ .fd = q.otfd, .events = POLLIN };
}
void qs_dispatch(struct pollfd *p) {
	if (q.otfd >= 0 && (p->revents & POLLIN)) {
		uint64_t n;
		(void)!read(q.otfd, &n, sizeof(n));
		osd_hide();
	}
}
void qs_redraw(void) {
	qdraw();
	odraw();
}
