#ifndef XDE_PAINT_H
#define XDE_PAINT_H
/* Small CPU painter shared by the compositor and the shell clients:
 * premultiplied ARGB32 canvas, AA lines, rounded rect coverage, fcft text. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pixman.h>
#include <fcft/fcft.h>

/* w x h are the units everybody draws in. On a scaled screen s is the scale
 * and pw x ph the real pixels behind px; s = 0 means 1:1 (pw, ph unused). */
struct canvas { uint32_t *px; int w, h; float s; int pw, ph; };
static inline float paint_s(const struct canvas *c) { return c->s > 0 ? c->s : 1; }
static inline int paint_pw(const struct canvas *c) { return c->s > 0 ? c->pw : c->w; }
static inline int paint_ph(const struct canvas *c) { return c->s > 0 ? c->ph : c->h; }
/* units to real pixels */
static inline int paint_at(const struct canvas *c, float v) {
	return c->s > 0 ? (int)(v * c->s + (v < 0 ? -0.5f : 0.5f)) : (int)v;
}

static inline uint32_t premul(uint32_t c, float cov) {
	float a = ((c >> 24) & 0xff) / 255.0f * cov;
	uint32_t r = (uint32_t)(((c >> 16) & 0xff) * a + 0.5f);
	uint32_t g = (uint32_t)(((c >> 8) & 0xff) * a + 0.5f);
	uint32_t b = (uint32_t)((c & 0xff) * a + 0.5f);
	return ((uint32_t)(a * 255 + 0.5f) << 24) | (r << 16) | (g << 8) | b;
}

static inline uint32_t over(uint32_t src, uint32_t dst) {
	uint32_t ia = 255 - (src >> 24);
	uint32_t out = 0;
	for (int s = 0; s < 32; s += 8) {
		uint32_t c = ((src >> s) & 0xff) + (((dst >> s) & 0xff) * ia + 127) / 255;
		out |= (c > 255 ? 255 : c) << s;
	}
	return out;
}

static inline uint32_t scale(uint32_t p, float k) {
	uint32_t out = 0;
	for (int s = 0; s < 32; s += 8) {
		out |= ((uint32_t)(((p >> s) & 0xff) * k + 0.5f)) << s;
	}
	return out;
}

void paint_fill(struct canvas *c, int x, int y, int w, int h, uint32_t color);
/* small filled disc, soft edge */
void paint_dot(struct canvas *c, float cx, float cy, float r, uint32_t color);
void paint_line(struct canvas *c, float x0, float y0, float x1, float y1,
	float width, uint32_t color);
float paint_rr_cov(int i, int j, float x0, float y0, float x1, float r);
/* Rounded rect fill (all four corners), AA. */
void paint_rrect(struct canvas *c, int x, int y, int w, int h, float r, uint32_t color);
uint32_t *paint_utf8_to_32(const char *s, size_t *len);
/* Draws text with its baseline at y, clipped to [clip_x0, clip_x1); returns advance width. */
int paint_text(struct canvas *c, struct fcft_font *font, const char *s,
	int x, int baseline, int max_x, uint32_t color);
int paint_text_width(struct fcft_font *font, const char *s);
/* Premultiplied sw x sh picture into a w x h box, smooth when the size differs. */
void paint_image(struct canvas *c, int x, int y, int w, int h, const uint32_t *src, int sw, int sh);
/* pixelsize= in attrs is in units; scaled screens get their own size of it.
 * "mono:" in front: fixed width, like a terminal */
struct fcft_font *paint_font(const char *attrs);
void paint_font_free(struct fcft_font *f);

#endif
