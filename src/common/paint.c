#include "paint.h"
#include <fontconfig/fontconfig.h>
#include <math.h>
#include <stdio.h>

void paint_fill(struct canvas *c, int x, int y, int w, int h, uint32_t color) {
	uint32_t p = premul(color, 1);
	int W = paint_pw(c), H = paint_ph(c);
	int x0 = paint_at(c, x), y0 = paint_at(c, y), x1 = paint_at(c, x + w), y1 = paint_at(c, y + h);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	for (int j = y0; j < y1 && j < H; j++)
		for (int i = x0; i < x1 && i < W; i++)
			c->px[j * W + i] = over(p, c->px[j * W + i]);
}

void paint_dot(struct canvas *c, float cx, float cy, float r, uint32_t color) {
	int W = paint_pw(c), H = paint_ph(c), n = (int)(r * paint_s(c)) + 1;
	int x0 = paint_at(c, cx), y0 = paint_at(c, cy);
	r *= paint_s(c);
	for (int y = -n; y <= n; y++)
		for (int x = -n; x <= n; x++) {
			float d = r - sqrtf((float)(x * x + y * y));
			int px = x0 + x, py = y0 + y;
			if (d <= -1 || px < 0 || py < 0 || px >= W || py >= H) continue;
			uint32_t *p = &c->px[py * W + px];
			*p = over(premul(color, d >= 0 ? 1 : 1 + d), *p);
		}
}

/* Anti aliased line of the given width, 4x4 supersampled. */
void paint_line(struct canvas *c, float x0, float y0, float x1, float y1,
		float width, uint32_t color) {
	float k = paint_s(c);
	int W = paint_pw(c), H = paint_ph(c);
	x0 *= k; y0 *= k; x1 *= k; y1 *= k; width *= k;
	int bx0 = (int)floorf(fminf(x0, x1) - width), bx1 = (int)ceilf(fmaxf(x0, x1) + width);
	int by0 = (int)floorf(fminf(y0, y1) - width), by1 = (int)ceilf(fmaxf(y0, y1) + width);
	float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy, hw = width / 2;
	for (int j = by0; j <= by1; j++) {
		if (j < 0 || j >= H) continue;
		for (int i = bx0; i <= bx1; i++) {
			if (i < 0 || i >= W) continue;
			int hits = 0;
			for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) {
				float px = i + (sx + 0.5f) / 4, py = j + (sy + 0.5f) / 4;
				float t = len2 > 0 ? ((px - x0) * dx + (py - y0) * dy) / len2 : 0;
				t = t < 0 ? 0 : t > 1 ? 1 : t;
				float qx = x0 + t * dx - px, qy = y0 + t * dy - py;
				if (qx * qx + qy * qy <= hw * hw) hits++;
			}
			if (hits) c->px[j * W + i] = over(premul(color, hits / 16.0f), c->px[j * W + i]);
		}
	}
}

/* Coverage of a rounded rect whose bottom is open (title bars only round on top). */
float paint_rr_cov(int i, int j, float x0, float y0, float x1, float r) {
	int hits = 0;
	for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) {
		float px = i + (sx + 0.5f) / 4, py = j + (sy + 0.5f) / 4;
		if (px < x0 || px > x1 || py < y0) continue;
		float cx = px < x0 + r ? x0 + r : px > x1 - r ? x1 - r : px;
		float cy = py < y0 + r ? y0 + r : py;
		float ddx = px - cx, ddy = py - cy;
		if (ddx * ddx + ddy * ddy <= r * r) hits++;
	}
	return hits / 16.0f;
}

static struct fcft_font *font_scaled(struct fcft_font *f, float s);

uint32_t *paint_utf8_to_32(const char *s, size_t *len) {
	size_t n = strlen(s);
	uint32_t *out = calloc(n + 1, 4);
	size_t k = 0;
	for (const unsigned char *p = (const unsigned char *)s; *p;) {
		uint32_t cp; int extra;
		if (*p < 0x80) { cp = *p; extra = 0; }
		else if ((*p & 0xe0) == 0xc0) { cp = *p & 0x1f; extra = 1; }
		else if ((*p & 0xf0) == 0xe0) { cp = *p & 0x0f; extra = 2; }
		else { cp = *p & 0x07; extra = 3; }
		p++;
		for (int e = 0; e < extra && (*p & 0xc0) == 0x80; e++, p++) cp = (cp << 6) | (*p & 0x3f);
		out[k++] = cp;
	}
	*len = k;
	return out;
}

int paint_text(struct canvas *c, struct fcft_font *font, const char *s,
		int x, int baseline, int max_x, uint32_t color) {
	if (!font || !s || !*s) return 0;
	if (c->s > 0) {
		font = font_scaled(font, c->s);
		x = paint_at(c, x); baseline = paint_at(c, baseline); max_x = paint_at(c, max_x);
	}
	int W = paint_pw(c), H = paint_ph(c);
	size_t len;
	uint32_t *u = paint_utf8_to_32(s, &len);
	struct fcft_text_run *run = fcft_rasterize_text_run_utf32(font, len, u, FCFT_SUBPIXEL_NONE);
	free(u);
	if (!run) return 0;
	pixman_image_t *dst = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, W, H, c->px, W * 4);
	pixman_region32_t clip;
	pixman_region32_init_rect(&clip, 0, 0, max_x > 0 ? max_x : 0, H);
	pixman_image_set_clip_region32(dst, &clip);
	pixman_color_t pc = {
		.red = ((color >> 16) & 0xff) * 257, .green = ((color >> 8) & 0xff) * 257,
		.blue = (color & 0xff) * 257, .alpha = (color >> 24) * 257,
	};
	pixman_image_t *src = pixman_image_create_solid_fill(&pc);
	int pen = x;
	for (size_t i = 0; i < run->count; i++) {
		const struct fcft_glyph *g = run->glyphs[i];
		if (g->is_color_glyph) {
			pixman_image_composite32(PIXMAN_OP_OVER, g->pix, NULL, dst, 0, 0, 0, 0,
				pen + g->x, baseline - g->y, g->width, g->height);
		} else {
			pixman_image_composite32(PIXMAN_OP_OVER, src, g->pix, dst, 0, 0, 0, 0,
				pen + g->x, baseline - g->y, g->width, g->height);
		}
		pen += g->advance.x;
	}
	pixman_image_unref(src);
	pixman_region32_fini(&clip);
	pixman_image_unref(dst);
	fcft_text_run_destroy(run);
	return c->s > 0 ? (int)ceilf((pen - x) / c->s) : pen - x;
}

int paint_text_width(struct fcft_font *font, const char *s) {
	if (!font || !s || !*s) return 0;
	size_t len;
	uint32_t *u = paint_utf8_to_32(s, &len);
	struct fcft_text_run *run = fcft_rasterize_text_run_utf32(font, len, u, FCFT_SUBPIXEL_NONE);
	free(u);
	if (!run) return 0;
	int w = 0;
	for (size_t i = 0; i < run->count; i++) w += run->glyphs[i]->advance.x;
	fcft_text_run_destroy(run);
	return w;
}

void paint_rrect(struct canvas *c, int ux, int uy, int uw, int uh, float r, uint32_t color) {
	int W = paint_pw(c), H = paint_ph(c);
	int x = paint_at(c, ux), y = paint_at(c, uy), w = paint_at(c, ux + uw) - x, h = paint_at(c, uy + uh) - y;
	r *= paint_s(c);
	for (int j = y; j < y + h; j++) {
		if (j < 0 || j >= H) continue;
		for (int i = x; i < x + w; i++) {
			if (i < 0 || i >= W) continue;
			bool corner = (i < x + r || i >= x + w - r) && (j < y + r || j >= y + h - r);
			float cov = 1;
			if (corner) {
				/* distance to the nearest corner center, 4x4 supersampled */
				int hits = 0;
				for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) {
					float px = i + (sx + 0.5f) / 4, py = j + (sy + 0.5f) / 4;
					/* 0 along an axis where the sample is between the corner centers
					 * (fractional radii put pixels on both sides of the boundary) */
					float dx = px < x + r ? px - (x + r) : px > x + w - r ? px - (x + w - r) : 0;
					float dy = py < y + r ? py - (y + r) : py > y + h - r ? py - (y + h - r) : 0;
					if (dx * dx + dy * dy <= r * r) hits++;
				}
				cov = hits / 16.0f;
			}
			if (cov > 0) c->px[j * W + i] = over(premul(color, cov), c->px[j * W + i]);
		}
	}
}

void paint_image(struct canvas *c, int x, int y, int w, int h, const uint32_t *src, int sw, int sh) {
	int W = paint_pw(c), H = paint_ph(c);
	int dx = paint_at(c, x), dy = paint_at(c, y), dw = paint_at(c, x + w) - dx, dh = paint_at(c, y + h) - dy;
	if (dw < 1 || dh < 1) return;
	pixman_image_t *si = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, sw, sh, (uint32_t *)src, sw * 4);
	pixman_image_t *di = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, W, H, c->px, W * 4);
	if (dw != sw || dh != sh) {
		pixman_transform_t t;
		pixman_transform_init_scale(&t, pixman_double_to_fixed((double)sw / dw), pixman_double_to_fixed((double)sh / dh));
		pixman_image_set_transform(si, &t);
		pixman_image_set_filter(si, dw < sw ? PIXMAN_FILTER_GOOD : PIXMAN_FILTER_BILINEAR, NULL, 0);
		pixman_image_set_repeat(si, PIXMAN_REPEAT_PAD); /* no transparent edge */
	}
	pixman_image_composite32(PIXMAN_OP_OVER, si, NULL, di, 0, 0, 0, 0, dx, dy, dw, dh);
	pixman_image_unref(si);
	pixman_image_unref(di);
}

/* ---------- fonts ---------- */

/* fonts handed out, so a scaled screen can get the same one at its own size */
static struct face {
	struct fcft_font *base, *scaled[2]; /* two screens with different scales at once */
	float at[2];
	int last;
	char attrs[96];
} *faces;
static int nfaces;

static struct fcft_font *open_font(const char *attrs) {
	const char *names[] = {"Segoe UI Variable Text", "Selawik", "sans-serif"};
	return fcft_from_name(3, names, attrs);
}

static struct fcft_font *font_scaled(struct fcft_font *f, float s) {
	for (int i = 0; i < nfaces; i++) {
		struct face *e = &faces[i];
		if (e->base != f) continue;
		for (int k = 0; k < 2; k++) if (e->scaled[k] && e->at[k] == s) { e->last = k; return e->scaled[k]; }
		const char *ps = strstr(e->attrs, "pixelsize=");
		if (!ps) return f;
		char attrs[160], *end;
		float size = strtof(ps + 10, &end) * s;
		snprintf(attrs, sizeof(attrs), "%.*spixelsize=%d.%02d%s", (int)(ps - e->attrs), e->attrs,
			(int)size, (int)(size * 100) % 100, end); /* no "%f": the locale may write a comma */
		struct fcft_font *n = open_font(attrs);
		if (!n) return f;
		int k = !e->last;
		if (e->scaled[k]) fcft_destroy(e->scaled[k]);
		e->scaled[k] = n;
		e->at[k] = s;
		e->last = k;
		return n;
	}
	return f;
}

struct fcft_font *paint_font(const char *datadir, const char *attrs) {
	static bool inited;
	if (!inited) {
		fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
		FcInit();
		char dir[512];
		snprintf(dir, sizeof(dir), "%s/fonts", datadir);
		FcConfigAppFontAddDir(NULL, (const FcChar8 *)dir);
		inited = true;
	}
	struct fcft_font *f = open_font(attrs);
	struct face *m = f ? realloc(faces, (nfaces + 1) * sizeof(*m)) : NULL;
	if (m) {
		faces = m;
		faces[nfaces] = (struct face){ .base = f };
		snprintf(faces[nfaces++].attrs, sizeof(m->attrs), "%s", attrs);
	}
	return f;
}

void paint_font_free(struct fcft_font *f) {
	if (!f) return;
	for (int i = 0; i < nfaces; i++) {
		if (faces[i].base != f) continue;
		for (int k = 0; k < 2; k++) if (faces[i].scaled[k]) fcft_destroy(faces[i].scaled[k]);
		faces[i] = faces[--nfaces];
		break;
	}
	fcft_destroy(f);
}

