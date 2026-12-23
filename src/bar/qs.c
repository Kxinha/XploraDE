/* Quick settings flyout (volume slider + output picker), volume OSD and the
 * speaker glyph used by the taskbar. Win11 look, pixman only. */
#define _GNU_SOURCE
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <sys/wait.h>
#include "shell.h"
#include "audio.h"
#include "net.h"
#include "bt.h"
#include <xkbcommon/xkbcommon-keysyms.h>

#define QW 360
#define QPAD 20
#define ROW 40
#define NROWS 6      /* Wi-Fi networks shown */
#define PWH 48       /* password row under the chosen network */
static int net_h(void);
static int top_h(void);
#define SLIDER_Y (top_h() + 24)
#define NBT 6        /* Bluetooth devices shown */
#define REQH 96      /* pairing panel */
#define OSD_W 200
#define OSD_H 48

static struct {
	/* flyout */
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct buf bufs[2];
	bool configured, frame_pending, dirty;
	int h, part;
	double mx, my;
	int hover;          /* -2 mute btn, -3 slider, 0..n sink rows, -1 none */
	bool dragging;
	int drag;           /* slider being dragged: -3 output, -5 mic, 1100+i app */
	/* osd */
	enum { OSD_VOL, OSD_BRIGHT, OSD_MIC } okind;
	int bright;
	struct wl_surface *osurf;
	struct zwlr_layer_surface_v1 *ols;
	struct buf obufs[2];
	bool oconfigured, oframe_pending, odirty;
	int otfd;
	/* Wi-Fi password box under network row pw_ap (-1 closed) */
	int pw_ap;
	char pw[128];
	char bt_entry[17]; /* PIN / passkey typed for the pairing agent */
} q = { .hover = -1, .otfd = -1, .pw_ap = -1 };

/* xde-settings PAGE, detached */
static void open_settings(const char *page) {
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		if (fork() == 0) {
			execlp("xde-settings", "xde-settings", page, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0) waitpid(pid, NULL, 0);
}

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
/* wired: an RJ45 plug seen from the front (outline, contacts) with its cable.
 * Outline only, so it sits on any background (bar, hovered rows). */
static void draw_wired(struct canvas *c, float x, float y, uint32_t color) {
	float l = x + 2.6f, r = x + 13.4f, t = y + 1.6f, bt = y + 9.6f;
	paint_line(c, l, t, r, t, 1.2f, color);
	paint_line(c, l, t, l, bt, 1.2f, color);
	paint_line(c, r, t, r, bt, 1.2f, color);
	paint_line(c, l, bt, x + 5.5f, bt, 1.2f, color);               /* latch notch */
	paint_line(c, x + 10.5f, bt, r, bt, 1.2f, color);
	paint_line(c, x + 5.5f, bt, x + 5.5f, y + 12, 1.2f, color);
	paint_line(c, x + 10.5f, bt, x + 10.5f, y + 12, 1.2f, color);
	paint_line(c, x + 5.5f, y + 12, x + 10.5f, y + 12, 1.2f, color);
	for (int k = 0; k < 4; k++)                                    /* contacts */
		paint_fill(c, (int)x + 5 + k * 2, (int)y + 3, 1, 3, premul(color, 1));
	paint_line(c, x + 8, y + 12, x + 8, y + 16, 1.8f, color);       /* cable */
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
		/* menu_sel is translucent: lay it over the panel color, not the ring */
		paint_rrect(c, x + 1, y + 1, 38, 18, 9, t->menu_bg);
		if (hover) paint_rrect(c, x + 1, y + 1, 38, 18, 9, t->menu_sel);
		paint_rrect(c, x + 5, y + 5, 10, 10, 5, t->bar_fg);
	}
}

static int nshown(void) {
	if (!net_wifi_enabled()) return 0;
	return net_naps() < NROWS ? net_naps() : NROWS;
}
/* network part of the flyout, on top (Win11 puts Wi-Fi/VPN above volume) */
/* end of the Wi-Fi list: rows start 16 px under the header */
/* row for the wired connection, under the header */
static int wired_h(void) { return net_kind() == NET_WIRED ? ROW + 4 : 0; }
static int list_end(void) {
	return 56 + wired_h() + (nshown() ? 16 + nshown() * ROW : 0) + (q.pw_ap >= 0 ? PWH : 0);
}
#define LINK_H 36    /* "Network settings" link at the end of the part */
static int net_h(void) {
	if (!net_ok() || (q.part && q.part != HIT_NETWORK)) return 0;
	int h = list_end();
	if (net_nvpn()) h += 28 + net_nvpn() * ROW;
	return h + LINK_H + 8;
}
static int ap_y(int i) { return 56 + wired_h() + 16 + i * ROW + (q.pw_ap >= 0 && i > q.pw_ap ? PWH : 0); }
static int vpn_y0(void) { return list_end() + 28; }

/* 100 wifi switch, 200+i network row, 300 connect button, 500 password box,
 * 400+i vpn switch row, 150 wired row, 151 settings link, -1 nothing */
static int nhit(double x, double y) {
	if (y >= 16 && y < 56) return net_has_wifi() && x >= QW - QPAD - 48 ? 100 : -1;
	if (wired_h() && y >= 56 && y < 56 + ROW && x >= 8 && x < QW - 8) return 150;
	int ly = net_h() - 8 - LINK_H;
	if (y >= ly && y < ly + LINK_H - 4 && x >= 8 && x < QW - 8) return 151;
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
	const char *title = net_has_wifi() ? "Wi-Fi" : "Network";
	paint_text(c, b.font_big, title, QPAD, 16 + 26, QW, t->bar_fg);
	if (net_has_wifi()) draw_switch(c, QW - QPAD - 40, 26, net_wifi_enabled(), q.hover == 100);
	else {
		const char *st = net_kind() == NET_WIRED ? "Ethernet connected" : "Not connected";
		int w = paint_text_width(b.font, st);
		paint_text(c, b.font, st, QW - QPAD - w, 16 + 20 + asc / 2, QW, t->bar_fg2);
	}
	if (wired_h()) {
		int ry = 56, cy = ry + ROW / 2;
		if (q.hover == 150) paint_rrect(c, 8, ry + 2, QW - 16, ROW - 4, 4, t->menu_sel);
		draw_wired(c, QPAD, cy - 8, t->bar_fg);
		const char *nm = net_name()[0] ? net_name() : "Ethernet";
		paint_text(c, b.font, nm, QPAD + 30, cy - 3, QW - QPAD - 10, t->bar_fg);
		char sub[64];
		if (net_speed() && net_speed() < 1000000)
			snprintf(sub, sizeof(sub), "Ethernet  ·  Connected  ·  %u Mb/s", net_speed());
		else snprintf(sub, sizeof(sub), "Ethernet  ·  Connected");
		paint_text(c, b.font, sub, QPAD + 30, cy + 13, QW - QPAD - 10, t->bar_fg2);
	}
	{
		int ly = net_h() - 8 - LINK_H;
		if (q.hover == 151) paint_rrect(c, 8, ly, QW - 16, LINK_H - 4, 4, t->menu_sel);
		const char *ls = "Network settings";
		paint_text(c, b.font, ls, QPAD, ly + (LINK_H - 4) / 2 + asc / 2 - 1, QW, t->accent);
		float ax = QW - QPAD - 4, ay = ly + (LINK_H - 4) / 2.0f;
		paint_line(c, ax - 3, ay - 4, ax + 1, ay, 1.3f, t->bar_fg2);
		paint_line(c, ax + 1, ay, ax - 3, ay + 4, 1.3f, t->bar_fg2);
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
			const char *cs = "Connected";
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
			const char *show = nch ? dots : "Network security key";
			int ex = paint_text(c, b.font, show, QPAD + 10, py + 16 + asc / 2 - 1, QPAD + fw - 8,
				nch ? t->bar_fg : t->bar_fg2);
			paint_fill(c, QPAD + 10 + (nch ? ex : 0) + 1, py + 8, 1, 16, premul(t->bar_fg, 1));
			int bx = QW - QPAD - 88;
			paint_rrect(c, bx, py, 88, 32, 4, q.hover == 300 ? t->bar_hover : t->accent);
			if (q.hover == 300) paint_rrect(c, bx, py, 88, 32, 4, t->accent);
			int lw = paint_text_width(b.font, "Connect");
			paint_text(c, b.font, "Connect", bx + (88 - lw) / 2, py + 16 + asc / 2 - 1, QW, 0xffffffff);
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
	if (audio_ok() || bt_ok()) paint_fill(c, 1, net_h() - 1, QW - 2, 1, premul(t->menu_border, 1));
}

/* ---------- Bluetooth ---------- */

static void draw_bt_rune(struct canvas *c, float x, float y, uint32_t col);

void draw_bt_glyph(struct canvas *c, float x, float y, uint32_t col) { draw_bt_rune(c, x, y, col); }
static void draw_bt_rune(struct canvas *c, float x, float y, uint32_t col) {
	/* the Bluetooth mark in a 10x16 box */
	paint_line(c, x + 5, y, x + 5, y + 16, 1.3f, col);
	paint_line(c, x + 5, y, x + 10, y + 4, 1.3f, col);
	paint_line(c, x + 10, y + 4, x, y + 12, 1.3f, col);
	paint_line(c, x + 5, y + 16, x + 10, y + 12, 1.3f, col);
	paint_line(c, x + 10, y + 12, x, y + 4, 1.3f, col);
}
static int bt_shown(void) {
	if (!bt_powered()) return 0;
	return bt_ndev() < NBT ? bt_ndev() : NBT;
}
/* row the pairing panel follows: -2 no panel, -1 above the list */
static int req_row(void) {
	if (bt_req() == BTREQ_NONE || !bt_powered()) return -2;
	int i = bt_req_dev();
	return i >= 0 && i < bt_shown() ? i : -1;
}
static int bt_end(void) {
	if (!bt_powered()) return 56;
	return 72 + bt_shown() * ROW + (req_row() != -2 ? REQH : 0) + (bt_shown() ? 0 : 32);
}
static int bt_h(void) { return bt_ok() && (!q.part || q.part == HIT_BT) ? bt_end() + 12 : 0; }
static int top_h(void) { return net_h() + bt_h(); }
static int dev_y(int i) {
	int rr = req_row();
	return 72 + i * ROW + (rr != -2 && (rr == -1 || i > rr) ? REQH : 0);
}
static int req_y(void) { int rr = req_row(); return rr == -1 ? 72 : 72 + (rr + 1) * ROW; }
static bool req_typed(void) { return bt_req() == BTREQ_PIN || bt_req() == BTREQ_PASSKEY; }
#define BTN_W 84
static void bt_answer(bool yes);
/* coordinates relative to the section: 600 switch, 700+i device, 800 yes, 801 no */
static int bthit(double x, double y) {
	if (y >= 16 && y < 56) return x >= QW - QPAD - 48 ? 600 : -1;
	if (req_row() != -2) {
		int py = req_y() + 52;
		if (y >= py && y < py + 32) {
			if (x >= QW - QPAD - BTN_W) return bt_req() == BTREQ_DISPLAY ? 800 : 801;
			if (x >= QW - QPAD - 2 * BTN_W - 8 && bt_req() != BTREQ_DISPLAY) return 800;
		}
	}
	for (int i = 0; i < bt_shown(); i++) {
		int ry = dev_y(i);
		if (y >= ry && y < ry + ROW && x >= 8 && x < QW - 8) return 700 + i;
	}
	return -1;
}

static void draw_btn(struct canvas *c, int x, int y, const char *label, bool primary, bool hover) {
	const struct xde_theme *t = &b.theme;
	int asc = b.font ? b.font->ascent : 10;
	if (primary) paint_rrect(c, x, y, BTN_W, 32, 4, hover ? t->bar_hover : t->accent);
	if (primary && hover) paint_rrect(c, x, y, BTN_W, 32, 4, t->accent);
	if (!primary) {
		paint_rrect(c, x, y, BTN_W, 32, 4, t->menu_field_border);
		paint_rrect(c, x + 1, y + 1, BTN_W - 2, 30, 3, hover ? t->menu_sel : t->menu_field);
	}
	int lw = paint_text_width(b.font, label);
	paint_text(c, b.font, label, x + (BTN_W - lw) / 2, y + 16 + asc / 2 - 1, x + BTN_W,
		primary ? 0xffffffff : t->bar_fg);
}

static void draw_bt(struct canvas *c, int oy) {
	const struct xde_theme *t = &b.theme;
	int asc = b.font ? b.font->ascent : 10;
	paint_text(c, b.font_big, "Bluetooth", QPAD, oy + 16 + 26, QW, t->bar_fg);
	draw_switch(c, QW - QPAD - 40, oy + 26, bt_powered(), q.hover == 600);
	if (bt_powered() && !bt_shown()) {
		paint_text(c, b.font, "Searching for devices...", QPAD, oy + 72 + 10 + asc / 2, QW - QPAD,
			t->bar_fg2);
	}
	for (int i = 0; i < bt_shown(); i++) {
		const struct bt_dev *d = bt_dev(i);
		int ry = oy + dev_y(i), cy = ry + ROW / 2;
		if (q.hover == 700 + i || (req_row() == i)) paint_rrect(c, 8, ry + 2, QW - 16, ROW - 4, 4, t->menu_sel);
		draw_bt_rune(c, QPAD + 3, cy - 8, d->connected ? t->accent : t->bar_fg);
		const char *st = d->busy ? (d->connected ? "Disconnecting..." : d->paired ? "Connecting..." : "Pairing...") :
			d->failed ? "Couldn't connect" : d->connected ? "Connected" : d->paired ? "Paired" : "";
		int sw = st[0] ? paint_text_width(b.font, st) + 12 : 0;
		paint_text(c, b.font, d->name, QPAD + 30, cy + asc / 2 - 1, QW - QPAD - sw, t->bar_fg);
		if (st[0]) paint_text(c, b.font, st, QW - QPAD - sw + 12, cy + asc / 2 - 1, QW, t->bar_fg2);
	}
	if (req_row() != -2) {
		int py = oy + req_y(), r = bt_req(), di = bt_req_dev();
		char title[96];
		snprintf(title, sizeof(title), "Pair with %s", di >= 0 ? bt_dev(di)->name : "device");
		if (r == BTREQ_AUTH) snprintf(title, sizeof(title), "%s wants to connect", di >= 0 ? bt_dev(di)->name : "Device");
		paint_text(c, b.font, title, QPAD, py + 16, QW - QPAD, t->bar_fg);
		const char *hint = r == BTREQ_CONFIRM ? "Confirm the code shown on the device" :
			r == BTREQ_DISPLAY ? "Type this code on the device" :
			r == BTREQ_AUTH ? "Allow this device?" : "Enter the device PIN";
		paint_text(c, b.font, hint, QPAD, py + 38, QW - QPAD, t->bar_fg2);
		int ry = py + 52, fw = QW - 2 * QPAD - 2 * BTN_W - 16;
		if (r == BTREQ_CONFIRM || r == BTREQ_DISPLAY) {
			char code[16];
			snprintf(code, sizeof(code), "%06u", bt_req_passkey());
			paint_text(c, b.font_big, code, QPAD, ry + 16 + (b.font_big ? b.font_big->ascent : 12) / 2 - 1,
				QPAD + fw + BTN_W, t->bar_fg);
		} else if (req_typed()) {
			paint_rrect(c, QPAD, ry, fw, 32, 4, t->accent);
			paint_rrect(c, QPAD + 1, ry + 1, fw - 2, 30, 3, t->menu_field);
			int ex = paint_text(c, b.font, q.bt_entry, QPAD + 10, ry + 16 + asc / 2 - 1, QPAD + fw - 8, t->bar_fg);
			paint_fill(c, QPAD + 10 + ex + 1, ry + 8, 1, 16, premul(t->bar_fg, 1));
		}
		if (r == BTREQ_DISPLAY) draw_btn(c, QW - QPAD - BTN_W, ry, "OK", true, q.hover == 800);
		else {
			draw_btn(c, QW - QPAD - 2 * BTN_W - 8, ry, r == BTREQ_AUTH ? "Allow" : "Pair", true, q.hover == 800);
			draw_btn(c, QW - QPAD - BTN_W, ry, r == BTREQ_AUTH ? "Deny" : "Cancel", false, q.hover == 801);
		}
	}
	if (audio_ok()) paint_fill(c, 1, oy + bt_h() - 1, QW - 2, 1, premul(t->menu_border, 1));
}

/* ---------- flyout ---------- */

static int slider_x0(void) { return QPAD + 40; }
static int slider_x1(void) { return QW - QPAD - 44; }

/* sound part: output slider, mic slider, then three lists (outputs,
 * microphones, per app volume mixer); hits: -2/-3 output mute/slider,
 * -4/-5 mic mute/slider, 0+i output, 900+i mic, 1000+i app mute, 1100+i app slider */
static int mic_h(void) { return audio_n(AK_SOURCE) ? 40 : 0; }
static int sec_n(int k) { return k == 0 ? audio_nsinks() : k == 1 ? audio_n(AK_SOURCE) : audio_n(AK_STREAM); }
static int sec_y(int which) {
	int y = SLIDER_Y + 40 + mic_h() + 24;
	for (int k = 0; k < which; k++) if (sec_n(k)) y += 28 + sec_n(k) * ROW + 24;
	return y;
}
static int flyout_h(void) {
	if (!audio_ok() || (q.part && q.part != HIT_SOUND)) return top_h() + 4;
	return sec_y(3) - 24 + 16;
}
/* slider value at x: shared by the output, mic and app sliders */
static float slider_val(double x) {
	float v = (float)((x - slider_x0()) / (slider_x1() - slider_x0()));
	return roundf((v < 0 ? 0 : v > 1 ? 1 : v) * 100) / 100;
}

static int qhit(double x, double y) {
	if (y < net_h()) return nhit(x, y);
	if (y < top_h()) return bthit(x, y - net_h());
	if (!audio_ok() || (q.part && q.part != HIT_SOUND)) return -1;
	if (y >= SLIDER_Y && y < SLIDER_Y + 40) {
		if (x >= QPAD - 4 && x < QPAD + 36) return -2;
		if (x >= slider_x0() - 8 && x < slider_x1() + 8) return -3;
	}
	if (mic_h() && y >= SLIDER_Y + 40 && y < SLIDER_Y + 80) {
		if (x >= QPAD - 4 && x < QPAD + 36) return -4;
		if (x >= slider_x0() - 8 && x < slider_x1() + 8) return -5;
	}
	for (int k = 0; k < 3; k++) {
		int ly = sec_y(k) + 28, n = sec_n(k);
		if (!n || y < ly || y >= ly + n * ROW || x < 8 || x >= QW - 8) continue;
		int i = (int)(y - ly) / ROW;
		if (k == 0) return i;
		if (k == 1) return 900 + i;
		if (x < QPAD + 36) return 1000 + i;
		if (x >= slider_x0() - 8 && x < slider_x1() + 8) return 1100 + i;
		return -1;
	}
	return -1;
}

static void qframe_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener qframe_listener = { .done = qframe_done };

/* track + thumb at height sy; pct prints the value at the right */
static void qslider(struct canvas *c, int sy, float vol, bool muted, bool hot, bool pct) {
	const struct xde_theme *t = &b.theme;
	int x0 = slider_x0(), x1 = slider_x1();
	paint_rrect(c, x0, sy - 2, x1 - x0, 4, 2, t->menu_field_border);
	int tx = x0 + (int)((x1 - x0) * vol + 0.5f);
	paint_rrect(c, x0, sy - 2, tx - x0, 4, 2, muted ? t->bar_fg2 : t->accent);
	paint_rrect(c, tx - 10, sy - 10, 20, 20, 10, t->menu_field_border);
	paint_rrect(c, tx - 9, sy - 9, 18, 18, 9, t->menu_field);
	float inner = hot ? 7 : 5;
	paint_rrect(c, tx - inner, sy - inner, 2 * inner, 2 * inner, inner, muted ? t->bar_fg2 : t->accent);
	char v[8];
	snprintf(v, sizeof(v), "%d", (int)(vol * 100 + 0.5f));
	struct fcft_font *f = pct ? b.font_big : b.font;
	int pw = paint_text_width(f, v);
	paint_text(c, f, v, QW - QPAD - pw, sy + (f ? f->ascent : 12) / 2 - 1, QW, t->bar_fg);
}
/* microphone glyph 16x16, struck through when muted */
static void draw_mic(struct canvas *c, float x, float y, uint32_t fg, bool muted) {
	paint_rrect(c, x + 5, y, 6, 10, 3, fg);
	paint_line(c, x + 2.5f, y + 7, x + 2.5f, y + 9, 1.2f, fg);
	paint_line(c, x + 13.5f, y + 7, x + 13.5f, y + 9, 1.2f, fg);
	paint_line(c, x + 2.5f, y + 9, x + 8, y + 13, 1.2f, fg);
	paint_line(c, x + 13.5f, y + 9, x + 8, y + 13, 1.2f, fg);
	paint_line(c, x + 8, y + 13, x + 8, y + 16, 1.2f, fg);
	if (muted) paint_line(c, x, y, x + 16, y + 16, 1.4f, fg);
}

static void rescale(void *d) { qs_redraw(); }
static void qdraw(void) {
	if (!q.surf || !q.configured) return;
	if (q.frame_pending) { q.dirty = true; return; }
	struct canvas c;
	struct buf *x = surf_buf(q.surf, q.bufs, QW, q.h, &c);
	if (!x) { q.dirty = true; return; }
	const struct xde_theme *t = &b.theme;
	memset(x->px, 0, x->size);
	paint_rrect(&c, 0, 0, QW, q.h, 8, t->menu_border);
	paint_rrect(&c, 1, 1, QW - 2, q.h - 2, 7, t->menu_bg);
	int asc = b.font ? b.font->ascent : 10;
	if (net_h()) draw_net(&c);
	if (bt_h()) draw_bt(&c, net_h());
	if (!audio_ok() || (q.part && q.part != HIT_SOUND)) goto commit;
	float vol = audio_volume();
	bool muted = audio_muted();
	/* mute button + slider + percent (Win11 quick settings volume row) */
	int sy = SLIDER_Y + 20;
	if (q.hover == -2) paint_rrect(&c, QPAD - 4, SLIDER_Y + 4, 36, 32, 4, t->menu_sel);
	draw_speaker(&c, QPAD + 4, sy - 8, 16, vol, muted, t->bar_fg);
	qslider(&c, sy, vol, muted, q.hover == -3 || (q.dragging && q.drag == -3), true);
	if (mic_h()) {
		int d = audio_default_of(AK_SOURCE), my = sy + 40;
		bool mm = audio_mute_of(AK_SOURCE, d);
		if (q.hover == -4) paint_rrect(&c, QPAD - 4, SLIDER_Y + 44, 36, 32, 4, t->menu_sel);
		draw_mic(&c, QPAD + 4, my - 8, mm ? t->bar_fg2 : t->bar_fg, mm);
		qslider(&c, my, audio_vol_of(AK_SOURCE, d), mm, q.hover == -5 || (q.dragging && q.drag == -5), true);
	}
	static const char *heads[] = { "Sound output", "Microphone", "Volume mixer" };
	for (int k = 0; k < 3; k++) {
		int n = sec_n(k);
		if (!n) continue;
		int hy = sec_y(k);
		paint_fill(&c, 1, hy - 12, QW - 2, 1, premul(t->menu_border, 1));
		paint_text(&c, b.font_big, heads[k], QPAD, hy + 14, QW, t->bar_fg);
		int ly = hy + 28, def = k < 2 ? audio_default_of(k) : -1;
		for (int i = 0; i < n; i++) {
			int ry = ly + i * ROW;
			const struct audio_sink *nd = audio_node(k, i);
			if (k == 2) { /* app: icon (click = mute), slider, percent */
				bool am = audio_mute_of(AK_STREAM, i);
				if (q.hover == 1000 + i) paint_rrect(&c, QPAD - 4, ry + 4, 36, 32, 4, t->menu_sel);
				draw_app_icon(&c, QPAD + 2, ry + 8, 24, nd->icon && *nd->icon ? nd->icon : nd->name, nd->icon);
				if (am) paint_line(&c, QPAD, ry + 8, QPAD + 28, ry + 32, 2, t->bar_fg);
				qslider(&c, ry + ROW / 2 + 6, audio_vol_of(AK_STREAM, i), am,
					q.hover == 1100 + i || (q.dragging && q.drag == 1100 + i), false);
				char lbl[160];
				snprintf(lbl, sizeof(lbl), "%s%s%s", nd->name, nd->desc && *nd->desc ? " · " : "", nd->desc ? nd->desc : "");
				paint_text(&c, b.font, lbl, slider_x0(), ry + 14, QW - QPAD, t->bar_fg2);
				continue;
			}
			int hv = k == 0 ? i : 900 + i;
			if (q.hover == hv) paint_rrect(&c, 8, ry + 2, QW - 16, ROW - 4, 4, t->menu_sel);
			float rcx = QPAD + 8, rcy = ry + ROW / 2.0f;
			if (i == def) {
				paint_rrect(&c, rcx - 8, rcy - 8, 16, 16, 8, t->accent);
				paint_rrect(&c, rcx - 3.5f, rcy - 3.5f, 7, 7, 3.5f, t->menu_field);
			} else {
				paint_rrect(&c, rcx - 8, rcy - 8, 16, 16, 8, t->bar_fg2);
				paint_rrect(&c, rcx - 7, rcy - 7, 14, 14, 7, t->menu_bg);
			}
			paint_text(&c, b.font, nd->desc, QPAD + 28, ry + ROW / 2 + asc / 2 - 1, QW - QPAD, t->bar_fg);
		}
	}
commit:
	hidpi_attach(q.surf, x->wl, QW, q.h);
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
	hidpi_del(q.surf);
	wl_surface_destroy(q.surf);
	q.surf = NULL;
	q.ls = NULL;
	shm_bufs_free(q.bufs);
	q.bufs[0].busy = q.bufs[1].busy = false;
	q.dragging = false;
	q.hover = -1;
	q.pw_ap = -1;
	memset(q.pw, 0, sizeof(q.pw));
	memset(q.bt_entry, 0, sizeof(q.bt_entry));
	bt_scan(false);
	draw_bar();
}

static void qs_resize(void) {
	int h = flyout_h();
	if (h <= 4) { qs_close(); return; }
	if (h == q.h) { qdraw(); return; }
	q.h = h;
	zwlr_layer_surface_v1_set_size(q.ls, QW, h);
	q.configured = false;
	wl_surface_commit(q.surf);
}

void qs_toggle(void) { qs_show(0); }
int qs_part(void) { return q.surf ? q.part : -1; }

void qs_show(int part) {
	if (q.surf) {
		bool same = q.part == part;
		qs_close();
		if (same) return;
	}
	q.part = part;
	panel_close();
	if (menu_is_open()) menu_close();
	q.surf = wl_compositor_create_surface(b.comp);
	hidpi_add(q.surf, rescale, NULL);
	q.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, q.surf, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-quicksettings");
	zwlr_layer_surface_v1_add_listener(q.ls, &qls_listener, NULL);
	popup_anchor(q.ls, true);
	/* on-demand keyboard: the compositor focuses it, focus loss closes it */
	zwlr_layer_surface_v1_set_keyboard_interactivity(q.ls,
		ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	q.h = 0;
	q.configured = q.frame_pending = q.dirty = false;
	qs_resize();
	if (q.surf && bt_h()) bt_scan(true);
	draw_bar();
}

static void slide_to(double x) {
	float v = slider_val(x);
	if (q.drag == -5) audio_set_vol_of(AK_SOURCE, audio_default_of(AK_SOURCE), v);
	else if (q.drag >= 1100) audio_set_vol_of(AK_STREAM, q.drag - 1100, v);
	else audio_set_volume(v);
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
		if (h == -3 || h == -5 || (h >= 1100 && h < 1200)) { q.dragging = true; q.drag = h; slide_to(q.mx); }
		else if (h == -2) audio_set_mute(!audio_muted());
		else if (h == -4) { int d = audio_default_of(AK_SOURCE); audio_set_mute_of(AK_SOURCE, d, !audio_mute_of(AK_SOURCE, d)); }
		else if (h >= 1000 && h < 1100) audio_set_mute_of(AK_STREAM, h - 1000, !audio_mute_of(AK_STREAM, h - 1000));
		else if (h >= 900 && h < 1000) audio_set_default_of(AK_SOURCE, h - 900);
		else if (h == 100) net_set_wifi(!net_wifi_enabled());
		else if (h == 150 || h == 151) { qs_close(); open_settings("network"); return; }
		else if (h == 600) bt_set_powered(!bt_powered());
		else if (h >= 700 && h < 800) bt_activate(h - 700);
		else if (h == 800 || h == 801) bt_answer(h == 800);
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

static void bt_answer(bool yes) {
	if (yes && req_typed() && !q.bt_entry[0]) return;
	bt_req_answer(yes, q.bt_entry);
	explicit_bzero(q.bt_entry, sizeof(q.bt_entry));
}

static bool bt_key(uint32_t sym, const char *utf8) {
	if (sym == XKB_KEY_Escape) { bt_answer(bt_req() == BTREQ_DISPLAY); return true; }
	if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { bt_answer(true); return true; }
	if (!req_typed()) return true;
	size_t n = strlen(q.bt_entry);
	if (sym == XKB_KEY_BackSpace) { if (n) q.bt_entry[n - 1] = 0; }
	else if (utf8[0] && !utf8[1] && n < (bt_req() == BTREQ_PASSKEY ? 6 : 16) &&
			(bt_req() == BTREQ_PIN ? utf8[0] > 0x20 && utf8[0] < 0x7f : utf8[0] >= '0' && utf8[0] <= '9')) {
		q.bt_entry[n] = utf8[0];
		q.bt_entry[n + 1] = 0;
	}
	qdraw();
	return true;
}

bool qs_key(uint32_t sym, const char *utf8) {
	if (q.surf && bt_h() && req_row() != -2 && q.pw_ap < 0) return bt_key(sym, utf8);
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

void bt_changed(void) {
	draw_bar();
	if (bt_req() == BTREQ_NONE) explicit_bzero(q.bt_entry, sizeof(q.bt_entry));
	if (q.surf) qs_resize();
}
/* the agent needs an answer: bring the flyout up where the question is */
void bt_request_ui(void) {
	if (!q.surf || !bt_h()) qs_show(HIT_BT);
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
	struct canvas c;
	struct buf *x = surf_buf(q.osurf, q.obufs, OSD_W, OSD_H, &c);
	if (!x) { q.odirty = true; return; }
	const struct xde_theme *t = &b.theme;
	memset(x->px, 0, x->size);
	paint_rrect(&c, 0, 0, OSD_W, OSD_H, OSD_H / 2.0f, t->menu_border);
	paint_rrect(&c, 1, 1, OSD_W - 2, OSD_H - 2, OSD_H / 2.0f - 1, t->menu_bg);
	float vol = audio_volume();
	bool muted = audio_muted();
	float iy = OSD_H / 2.0f - 8;
	if (q.okind == OSD_BRIGHT) {
		vol = q.bright / 100.0f;
		muted = false;
		paint_rrect(&c, 22, (int)iy + 4, 8, 8, 4, t->bar_fg);
		for (int k = 0; k < 8; k++) {
			float a = k * (float)M_PI / 4, ca = cosf(a), sa = sinf(a);
			paint_line(&c, 26 + ca * 6, iy + 8 + sa * 6, 26 + ca * 8, iy + 8 + sa * 8, 1.4f, t->bar_fg);
		}
	} else if (q.okind == OSD_MIC) {
		int d = audio_default_of(AK_SOURCE);
		vol = d < 0 ? 0 : audio_vol_of(AK_SOURCE, d);
		muted = d >= 0 && audio_mute_of(AK_SOURCE, d);
		paint_rrect(&c, 23, (int)iy, 6, 10, 3, t->bar_fg);
		paint_line(&c, 20, iy + 8, 26, iy + 12.5f, 1.4f, t->bar_fg);
		paint_line(&c, 32, iy + 8, 26, iy + 12.5f, 1.4f, t->bar_fg);
		paint_line(&c, 26, iy + 12, 26, iy + 16, 1.4f, t->bar_fg);
		if (muted) paint_line(&c, 19, iy + 1, 33, iy + 15, 1.6f, t->bar_fg);
	} else draw_speaker(&c, 18, iy, 16, vol, muted, t->bar_fg);
	int x0 = 48, x1 = OSD_W - 48, cy = OSD_H / 2;
	paint_rrect(&c, x0, cy - 2, x1 - x0, 4, 2, t->menu_field_border);
	if (!muted) paint_rrect(&c, x0, cy - 2, (int)((x1 - x0) * vol + 0.5f), 4, 2, t->accent);
	char pct[8];
	snprintf(pct, sizeof(pct), "%d", (int)(vol * 100 + 0.5f));
	int pw = paint_text_width(b.font, pct);
	paint_text(&c, b.font, pct, OSD_W - 20 - pw, cy + (b.font ? b.font->ascent : 10) / 2 - 1,
		OSD_W, t->bar_fg);
	hidpi_attach(q.osurf, x->wl, OSD_W, OSD_H);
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
	hidpi_del(q.osurf);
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
		hidpi_add(q.osurf, rescale, NULL);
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
	q.okind = OSD_VOL;
	if (!strncmp(cmd, "osd bright ", 11)) {
		q.okind = OSD_BRIGHT;
		q.bright = atoi(cmd + 11);
		osd_show();
		if (q.osurf) odraw();
		return;
	}
	if (!audio_ok()) return;
	if (!strcmp(cmd, "micmute")) {
		int d = audio_default_of(AK_SOURCE);
		if (d < 0) return;
		q.okind = OSD_MIC;
		audio_set_mute_of(AK_SOURCE, d, !audio_mute_of(AK_SOURCE, d));
		osd_show();
		if (q.osurf) odraw();
		return;
	}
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

/* test hook: rows of the sound part, in flyout coordinates */
void qs_dump(FILE *f) {
	if (!q.surf || !audio_ok()) return;
	fprintf(f, "qsl\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n", SLIDER_Y + 20, mic_h() ? SLIDER_Y + 60 : 0,
		sec_y(0) + 28, sec_y(1) + 28, sec_y(2) + 28, slider_x0(), slider_x1());
}
