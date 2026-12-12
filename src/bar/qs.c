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
#include "net.h"
#include <xkbcommon/xkbcommon-keysyms.h>

#define QW 360
#define QPAD 20
#define ROW 40
#define NROWS 6      /* Wi-Fi networks shown */
#define PWH 48       /* password row under the chosen network */
static int net_h(void);
#define SLIDER_Y (net_h() + 24)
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
	/* Wi-Fi password box under network row pw_ap (-1 closed) */
	int pw_ap;
	char pw[128];
} q = { .hover = -1, .otfd = -1, .pw_ap = -1 };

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

/* Wi-Fi: 3 arcs + dot from the bottom center, unlit arcs dimmed (Win11 style) */
static void draw_wifi(struct canvas *c, float cx, float by, int strength, bool off, uint32_t color) {
	int lit = strength > 66 ? 3 : strength > 33 ? 2 : strength > 0 ? 1 : 0;
	uint32_t dim = (color & 0x00ffffff) | 0x50000000;
	paint_rrect(c, cx - 1.5f, by - 3, 3, 3, 1.5f, color);
	for (int w = 0; w < 3; w++) {
		float r = 5.0f + w * 3.6f;
		uint32_t col = (w < lit && !off) ? color : dim;
		for (int seg = 0; seg < 8; seg++) {
			float a0 = -2.36f + seg * 1.57f / 8, a1 = a0 + 1.57f / 8;
			paint_line(c, cx + r * cosf(a0), by - 1.5f + r * sinf(a0), cx + r * cosf(a1),
				by - 1.5f + r * sinf(a1), 1.3f, col);
		}
	}
	if (off) {
		paint_line(c, cx + 5, by - 6, cx + 10, by - 1, 1.2f, color);
		paint_line(c, cx + 5, by - 1, cx + 10, by - 6, 1.2f, color);
	}
}
/* wired: a small monitor with a stand */
static void draw_wired(struct canvas *c, float x, float y, uint32_t color) {
	paint_rrect(c, x, y + 1, 16, 11, 1.5f, color);
	paint_rrect(c, x + 1.5f, y + 2.5f, 13, 8, 1, b.theme.bar_bg);
	paint_fill(c, (int)x + 7, (int)y + 12, 2, 2, premul(color, 1));
	paint_fill(c, (int)x + 4, (int)y + 14, 8, 1, premul(color, 1));
}
/* taskbar glyph for the current connection, in a 16x16 box at x,y */
void draw_net_glyph(struct canvas *c, float x, float y, uint32_t color) {
	if (net_kind() == NET_WIRED) draw_wired(c, x, y, color);
	else draw_wifi(c, x + 8, y + 14, net_strength(), net_kind() != NET_WIFI, color);
}

static void draw_switch(struct canvas *c, int x, int y, bool on, bool hover) {
	const struct xde_theme *t = &b.theme;
	if (on) {
		paint_rrect(c, x, y, 40, 20, 10, t->accent);
		paint_rrect(c, x + 24, y + 4, 12, 12, 6, 0xffffffff);
	} else {
		paint_rrect(c, x, y, 40, 20, 10, t->bar_fg2);
		paint_rrect(c, x + 1, y + 1, 38, 18, 9, hover ? t->menu_sel : t->menu_bg);
		paint_rrect(c, x + 5, y + 5, 10, 10, 5, t->bar_fg);
	}
}

static int nshown(void) {
	if (!net_wifi_enabled()) return 0;
	return net_naps() < NROWS ? net_naps() : NROWS;
}
/* network part of the flyout, on top (Win11 puts Wi-Fi/VPN above volume) */
/* end of the Wi-Fi list: rows start 16 px under the header */
static int list_end(void) {
	return 56 + (nshown() ? 16 + nshown() * ROW : 0) + (q.pw_ap >= 0 ? PWH : 0);
}
static int net_h(void) {
	if (!net_ok()) return 0;
	int h = list_end();
	if (net_nvpn()) h += 28 + net_nvpn() * ROW;
	return h + 12;
}
static int ap_y(int i) { return 56 + 16 + i * ROW + (q.pw_ap >= 0 && i > q.pw_ap ? PWH : 0); }
static int vpn_y0(void) { return list_end() + 28; }

/* 100 wifi switch, 200+i network row, 300 connect button, 500 password box,
 * 400+i vpn switch row, -1 nothing */
static int nhit(double x, double y) {
	if (y >= 16 && y < 56) return net_has_wifi() && x >= QW - QPAD - 48 ? 100 : -1;
	for (int i = 0; i < nshown(); i++) {
		int ry = ap_y(i);
		if (y >= ry && y < ry + ROW && x >= 8 && x < QW - 8) return 200 + i;
		if (i == q.pw_ap && y >= ry + ROW && y < ry + ROW + PWH)
			return x >= QW - QPAD - 88 ? 300 : 500;
	}
	for (int i = 0; i < net_nvpn(); i++) {
		int ry = vpn_y0() + i * ROW;
		if (y >= ry && y < ry + ROW && x >= 8 && x < QW - 8) return 400 + i;
	}
	return -1;
}

static void draw_net(struct canvas *c) {
	const struct xde_theme *t = &b.theme;
	int asc = b.font ? b.font->ascent : 10;
	const char *title = net_has_wifi() ? "Wi-Fi" : "Rede";
	paint_text(c, b.font_big, title, QPAD, 16 + 26, QW, t->bar_fg);
	if (net_has_wifi()) draw_switch(c, QW - QPAD - 40, 26, net_wifi_enabled(), q.hover == 100);
	else {
		const char *st = net_kind() == NET_WIRED ? "Cabo conectado" : "Sem conexão";
		int w = paint_text_width(b.font, st);
		paint_text(c, b.font, st, QW - QPAD - w, 16 + 20 + asc / 2, QW, t->bar_fg2);
	}
	for (int i = 0; i < nshown(); i++) {
		const struct net_ap *a = net_ap(i);
		int ry = ap_y(i), cy = ry + ROW / 2;
		if (q.hover == 200 + i || q.pw_ap == i) paint_rrect(c, 8, ry + 2, QW - 16, ROW - 4, 4, t->menu_sel);
		draw_wifi(c, QPAD + 8, cy + 7, a->strength, false, t->bar_fg);
		int tx = QPAD + 30;
		tx += paint_text(c, b.font, a->ssid, tx, cy + asc / 2 - 1, QW - QPAD - 90, t->bar_fg);
		if (a->secure) { /* padlock */
			float lx = tx + 8, ly = cy - 1;
			paint_rrect(c, lx, ly, 8, 6, 1, t->bar_fg2);
			paint_line(c, lx + 1.5f, ly, lx + 1.5f, ly - 2.5f, 1.1f, t->bar_fg2);
			paint_line(c, lx + 6.5f, ly, lx + 6.5f, ly - 2.5f, 1.1f, t->bar_fg2);
			paint_line(c, lx + 1.5f, ly - 2.5f, lx + 4, ly - 4.5f, 1.1f, t->bar_fg2);
			paint_line(c, lx + 4, ly - 4.5f, lx + 6.5f, ly - 2.5f, 1.1f, t->bar_fg2);
		}
		if (a->active) {
			const char *cs = "Conectado";
			int w = paint_text_width(b.font, cs);
			paint_text(c, b.font, cs, QW - QPAD - w, cy + asc / 2 - 1, QW, t->bar_fg2);
		}
		if (i == q.pw_ap) {
			int py = ry + ROW + 6, fw = QW - 2 * QPAD - 96;
			paint_rrect(c, QPAD, py, fw, 32, 4, t->accent);
			paint_rrect(c, QPAD + 1, py + 1, fw - 2, 30, 3, t->menu_field);
			char dots[3 * 64 + 1] = "";
			size_t nch = 0;
			for (const char *p = q.pw; *p; p++) if (((unsigned char)*p & 0xc0) != 0x80) nch++;
			for (size_t k = 0; k < nch && k < 64; k++) strcat(dots, "\xe2\x80\xa2");
			const char *show = nch ? dots : "Senha de segurança de rede";
			int ex = paint_text(c, b.font, show, QPAD + 10, py + 16 + asc / 2 - 1, QPAD + fw - 8,
				nch ? t->bar_fg : t->bar_fg2);
			paint_fill(c, QPAD + 10 + (nch ? ex : 0) + 1, py + 8, 1, 16, premul(t->bar_fg, 1));
			int bx = QW - QPAD - 88;
			paint_rrect(c, bx, py, 88, 32, 4, q.hover == 300 ? t->bar_hover : t->accent);
			if (q.hover == 300) paint_rrect(c, bx, py, 88, 32, 4, t->accent);
			int lw = paint_text_width(b.font, "Conectar");
			paint_text(c, b.font, "Conectar", bx + (88 - lw) / 2, py + 16 + asc / 2 - 1, QW, 0xffffffff);
		}
	}
	if (net_nvpn()) {
		int hy = vpn_y0() - 28;
		paint_text(c, b.font_big, "VPN", QPAD, hy + 20, QW, t->bar_fg);
		for (int i = 0; i < net_nvpn(); i++) {
			const struct net_vpn *v = net_vpn(i);
			int ry = vpn_y0() + i * ROW, cy = ry + ROW / 2;
			if (q.hover == 400 + i) paint_rrect(c, 8, ry + 2, QW - 16, ROW - 4, 4, t->menu_sel);
			/* shield */
			float sx = QPAD + 2, sy = cy - 7;
			paint_line(c, sx, sy + 2, sx + 6, sy, 1.2f, t->bar_fg);
			paint_line(c, sx + 6, sy, sx + 12, sy + 2, 1.2f, t->bar_fg);
			paint_line(c, sx, sy + 2, sx + 1, sy + 9, 1.2f, t->bar_fg);
			paint_line(c, sx + 12, sy + 2, sx + 11, sy + 9, 1.2f, t->bar_fg);
			paint_line(c, sx + 1, sy + 9, sx + 6, sy + 14, 1.2f, t->bar_fg);
			paint_line(c, sx + 11, sy + 9, sx + 6, sy + 14, 1.2f, t->bar_fg);
			paint_text(c, b.font, v->id, QPAD + 30, cy + asc / 2 - 1, QW - QPAD - 56, t->bar_fg);
			draw_switch(c, QW - QPAD - 40, cy - 10, v->active[0] != 0, false);
		}
	}
	if (audio_ok()) paint_fill(c, 1, net_h() - 1, QW - 2, 1, premul(t->menu_border, 1));
}

/* ---------- flyout ---------- */

static int slider_x0(void) { return QPAD + 40; }
static int slider_x1(void) { return QW - QPAD - 44; }

static int flyout_h(void) {
	if (!audio_ok()) return net_h() + 4;
	int n = audio_nsinks();
	return SLIDER_Y + 40 + 24 + 28 + n * ROW + 16;
}

static int qhit(double x, double y) {
	if (y < net_h()) return nhit(x, y);
	if (!audio_ok()) return -1;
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
	if (net_ok()) draw_net(&c);
	if (!audio_ok()) goto commit;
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
commit:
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
	q.pw_ap = -1;
	memset(q.pw, 0, sizeof(q.pw));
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
		else if (h == 100) net_set_wifi(!net_wifi_enabled());
		else if (h == 300) { if (q.pw[0]) { net_connect(q.pw_ap, q.pw); q.pw_ap = -1; memset(q.pw, 0, sizeof(q.pw)); qs_resize(); } }
		else if (h >= 400 && h < 500) net_vpn_toggle(h - 400);
		else if (h >= 200 && h < 300) {
			int i = h - 200;
			const struct net_ap *a = net_ap(i);
			if (a && a->active) net_disconnect(i);
			else if (q.pw_ap == i) { q.pw_ap = -1; qs_resize(); }
			else if (!net_connect(i, NULL)) {
				/* secured and never used: ask for the key inline, like Win11 */
				q.pw_ap = i;
				memset(q.pw, 0, sizeof(q.pw));
				qs_resize();
			}
		}
		else if (h == 500) {}
		else if (h >= 0) audio_set_default(h);
		return;
	}
	q.dragging = false;
	qdraw();
}
void qs_key_escape(void) { qs_close(); }

bool qs_key(uint32_t sym, const char *utf8) {
	if (!q.surf || q.pw_ap < 0) return false;
	if (sym == XKB_KEY_Escape) { q.pw_ap = -1; memset(q.pw, 0, sizeof(q.pw)); qs_resize(); return true; }
	if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		if (q.pw[0]) { net_connect(q.pw_ap, q.pw); q.pw_ap = -1; memset(q.pw, 0, sizeof(q.pw)); qs_resize(); }
		return true;
	}
	size_t n = strlen(q.pw);
	if (sym == XKB_KEY_BackSpace) {
		if (n) { do n--; while (n > 0 && ((unsigned char)q.pw[n] & 0xc0) == 0x80); q.pw[n] = 0; }
	} else if (utf8[0] && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f) {
		size_t l = strlen(utf8);
		if (n + l < sizeof(q.pw)) memcpy(q.pw + n, utf8, l + 1);
	} else return true;
	qdraw();
	return true;
}

/* quick settings button on the taskbar: network + speaker share one button */
int qs_button_w(void) {
	int k = net_ok() + audio_ok();
	return k == 2 ? 64 : 40;
}

void net_changed(void) {
	if (q.pw_ap >= net_naps()) q.pw_ap = -1;
	if (q.surf) qs_resize();
	draw_bar();
}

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
