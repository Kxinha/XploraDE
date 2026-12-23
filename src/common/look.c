#include "look.h"
#include <math.h>

uint32_t look_on_accent(const struct xde_theme *t) {
	uint32_t a = t->accent;
	float l = 0.2126f * ((a >> 16) & 0xff) + 0.7152f * ((a >> 8) & 0xff) + 0.0722f * (a & 0xff);
	return l > 190 ? 0xff101010 : 0xffffffff;
}

uint32_t look_mix(uint32_t a, uint32_t b, float k) {
	uint32_t out = 0xff000000u;
	for (int s = 0; s < 24; s += 8) {
		float x = (a >> s) & 0xff, y = (b >> s) & 0xff;
		out |= (uint32_t)(x + (y - x) * k + 0.5f) << s;
	}
	return out;
}

/* frame color outside, then the opaque inside */
static void framed(struct canvas *c, int x, int y, int w, int h, float r, uint32_t line, uint32_t fill) {
	paint_rrect(c, x, y, w, h, r, line | 0xff000000u);
	paint_rrect(c, x + 1, y + 1, w - 2, h - 2, r - 1, fill | 0xff000000u);
}

void look_panel(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t) {
	framed(c, x, y, w, h, LOOK_R, t->menu_border, t->menu_bg);
}

void look_hover(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t) {
	paint_rrect(c, x, y, w, h, LOOK_R - 1, t->menu_sel);
}

/* a see through fill with a crisp line around it: the line is worked out per
 * pixel because the inside must keep what is below */
void look_sel(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t) {
	float r = LOOK_R - 1, k = paint_s(c), R = r * k, lw = k < 1.5f ? 1 : (int)(k + 0.5f);
	int W = paint_pw(c), H = paint_ph(c);
	int x0 = paint_at(c, x), y0 = paint_at(c, y), x1 = paint_at(c, x + w), y1 = paint_at(c, y + h);
	int edge = (int)(R > lw ? R : lw) + 1; /* only this close to a side is there a line */
	uint32_t line = premul(t->accent, 1);
	paint_rrect(c, x, y, w, h, r, t->sel_bg);
	for (int j = y0 < 0 ? 0 : y0; j < y1 && j < H; j++) {
		bool mid = j >= y0 + edge && j < y1 - edge;
		for (int i = x0 < 0 ? 0 : x0; i < x1 && i < W; i++) {
			if (mid && i >= x0 + edge && i < x1 - edge) i = x1 - edge;
			if (i >= W) break;
			float px = i + 0.5f, py = j + 0.5f;
			float dx = px < x0 + R ? x0 + R - px : px > x1 - R ? px - (x1 - R) : 0;
			float dy = py < y0 + R ? y0 + R - py : py > y1 - R ? py - (y1 - R) : 0;
			float ex = px - x0 < x1 - px ? px - x0 : x1 - px, ey = py - y0 < y1 - py ? py - y0 : y1 - py;
			/* distance to the rounded outline, positive inside */
			float d = dx > 0 && dy > 0 ? R - sqrtf(dx * dx + dy * dy) : ex < ey ? ex : ey;
			float out = d + 0.5f, in = d - lw + 0.5f;
			float cov = (out < 0 ? 0 : out > 1 ? 1 : out) - (in < 0 ? 0 : in > 1 ? 1 : in);
			uint32_t *p = &c->px[(size_t)j * W + i];
			if (cov > 0) *p = over(scale(line, cov), *p);
		}
	}
}

void look_button(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t, bool hover, bool on) {
	framed(c, x, y, w, h, LOOK_R - 1, on || hover ? t->accent : t->btn_border, t->btn_bg);
	if (on) paint_rrect(c, x + 1, y + 1, w - 2, h - 2, LOOK_R - 2, t->sel_bg);
	if (hover) paint_rrect(c, x + 1, y + 1, w - 2, h - 2, LOOK_R - 2, t->menu_sel);
}

void look_field(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t, bool focus) {
	framed(c, x, y, w, h, LOOK_R - 1, focus ? t->accent : t->btn_border, t->menu_field);
}

void look_switch(struct canvas *c, int x, int y, const struct xde_theme *t, bool on, bool hover) {
	framed(c, x, y + 1, 40, 18, 9, on ? t->accent : t->btn_border, t->menu_field);
	if (on) paint_rrect(c, x + 1, y + 2, 38, 16, 8, t->sel_bg);
	int kx = on ? x + 20 : x;
	framed(c, kx, y, 20, 20, 10, on || hover ? t->accent : t->btn_border, t->btn_bg);
}

void look_radio(struct canvas *c, float cx, float cy, const struct xde_theme *t, bool on) {
	int x = (int)(cx - 9), y = (int)(cy - 9);
	framed(c, x, y, 18, 18, 9, on ? t->accent : t->btn_border, t->btn_bg);
	if (!on) return;
	paint_rrect(c, x + 1, y + 1, 16, 16, 8, t->sel_bg);
	paint_dot(c, x + 9, y + 9, 3.6f, t->bar_fg);
}

void look_groove(struct canvas *c, int x0, int x1, int cy, const struct xde_theme *t, float v, bool muted) {
	int tx = (int)((x1 - x0) * v + 0.5f);
	paint_rrect(c, x0, cy - 3, x1 - x0, 6, 3, look_mix(t->menu_bg, t->bar_fg, 0.2f));
	if (tx > 5) paint_rrect(c, x0, cy - 3, tx, 6, 3, muted ? t->bar_fg2 : t->accent);
}

void look_slider(struct canvas *c, int x0, int x1, int cy, const struct xde_theme *t, float v, bool muted, bool hot) {
	look_groove(c, x0, x1, cy, t, v, muted);
	int tx = x0 + (int)((x1 - x0) * v + 0.5f);
	framed(c, tx - 9, cy - 9, 18, 18, 9, hot ? t->accent : t->btn_border, t->btn_bg);
}

void look_chevron(struct canvas *c, float cx, float cy, float r, int dir, float width, uint32_t color) {
	float h = r / 2 * (dir < 0 ? -1 : 1);
	if (dir == 1 || dir == -1) {
		paint_line(c, cx - r, cy - h, cx, cy + h, width, color);
		paint_line(c, cx, cy + h, cx + r, cy - h, width, color);
	} else {
		paint_line(c, cx - h, cy - r, cx + h, cy, width, color);
		paint_line(c, cx + h, cy, cx - h, cy + r, width, color);
	}
}

void look_eye(struct canvas *c, float cx, float cy, uint32_t color) {
	for (int k = 0; k < 12; k++) {
		float a = -1 + k / 6.0f, b = a + 1 / 6.0f;
		paint_line(c, cx + a * 8, cy - (1 - a * a) * 5, cx + b * 8, cy - (1 - b * b) * 5, 1.2f, color);
		paint_line(c, cx + a * 8, cy + (1 - a * a) * 5, cx + b * 8, cy + (1 - b * b) * 5, 1.2f, color);
	}
	paint_dot(c, cx, cy, 2.2f, color);
}

void look_logo(struct canvas *c, float cx, float cy, float r, const struct xde_theme *t) {
	/* an accent diamond with an X cut through it */
	float k = paint_s(c);
	int W = paint_pw(c), x1 = paint_at(c, cx + r + 1), y1 = paint_at(c, cy + r + 1);
	if (x1 > W) x1 = W;
	if (y1 > paint_ph(c)) y1 = paint_ph(c);
	for (int j = paint_at(c, cy - r - 1) < 0 ? 0 : paint_at(c, cy - r - 1); j < y1; j++) {
		for (int i = paint_at(c, cx - r - 1) < 0 ? 0 : paint_at(c, cx - r - 1); i < x1; i++) {
			float cov = 0;
			for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) {
				float fx = (i + (sx + 0.5f) / 4) / k - cx, fy = (j + (sy + 0.5f) / 4) / k - cy;
				if ((fx < 0 ? -fx : fx) + (fy < 0 ? -fy : fy) <= r) cov += 1.0f / 16;
			}
			if (cov > 0) c->px[j * W + i] = over(premul(t->accent, cov), c->px[j * W + i]);
		}
	}
	float d = r * 0.382f;
	paint_line(c, cx - d, cy - d, cx + d, cy + d, r * 0.2f, look_on_accent(t));
	paint_line(c, cx - d, cy + d, cx + d, cy - d, r * 0.2f, look_on_accent(t));
}
