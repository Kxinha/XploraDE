/* Server side decorations in the Windows 11 style: 32 px title bar with
 * 46 px caption buttons, 8 px rounded top corners and a 1 px border.
 * Drawn on the CPU into a small ARGB buffer, only when something changed
 * (width, focus, title, hovered or pressed button, theme). */
#include "xde.h"
#include <drm_fourcc.h>
#include <fontconfig/fontconfig.h>
#include <math.h>
#include <wlr/interfaces/wlr_buffer.h>

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif

/* ---- a wlr_buffer backed by plain memory ---- */
struct pixbuf {
	struct wlr_buffer base;
	uint32_t *data;
	int stride;
};

static void pixbuf_destroy(struct wlr_buffer *b) {
	struct pixbuf *p = wl_container_of(b, p, base);
	free(p->data);
	free(p);
}

static bool pixbuf_begin(struct wlr_buffer *b, uint32_t flags, void **data,
		uint32_t *format, size_t *stride) {
	struct pixbuf *p = wl_container_of(b, p, base);
	if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) return false;
	*data = p->data;
	*format = DRM_FORMAT_ARGB8888;
	*stride = p->stride;
	return true;
}

static void pixbuf_end(struct wlr_buffer *b) {}

static const struct wlr_buffer_impl pixbuf_impl = {
	.destroy = pixbuf_destroy,
	.begin_data_ptr_access = pixbuf_begin,
	.end_data_ptr_access = pixbuf_end,
};

static struct pixbuf *pixbuf_create(int w, int h) {
	struct pixbuf *p = calloc(1, sizeof(*p));
	p->stride = w * 4;
	p->data = calloc((size_t)w * h, 4);
	wlr_buffer_init(&p->base, &pixbuf_impl, w, h);
	return p;
}

/* ---- tiny premultiplied ARGB painter ---- */
struct canvas { uint32_t *px; int w, h; };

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

static void fill(struct canvas *c, int x, int y, int w, int h, uint32_t color) {
	uint32_t p = premul(color, 1);
	for (int j = y < 0 ? 0 : y; j < y + h && j < c->h; j++)
		for (int i = x < 0 ? 0 : x; i < x + w && i < c->w; i++)
			c->px[j * c->w + i] = over(p, c->px[j * c->w + i]);
}

/* Anti aliased line of the given width, 4x4 supersampled. */
static void line(struct canvas *c, float x0, float y0, float x1, float y1,
		float width, uint32_t color) {
	int bx0 = (int)floorf(fminf(x0, x1) - width), bx1 = (int)ceilf(fmaxf(x0, x1) + width);
	int by0 = (int)floorf(fminf(y0, y1) - width), by1 = (int)ceilf(fmaxf(y0, y1) + width);
	float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy, hw = width / 2;
	for (int j = by0; j <= by1; j++) {
		if (j < 0 || j >= c->h) continue;
		for (int i = bx0; i <= bx1; i++) {
			if (i < 0 || i >= c->w) continue;
			int hits = 0;
			for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++) {
				float px = i + (sx + 0.5f) / 4, py = j + (sy + 0.5f) / 4;
				float t = len2 > 0 ? ((px - x0) * dx + (py - y0) * dy) / len2 : 0;
				t = t < 0 ? 0 : t > 1 ? 1 : t;
				float qx = x0 + t * dx - px, qy = y0 + t * dy - py;
				if (qx * qx + qy * qy <= hw * hw) hits++;
			}
			if (hits) c->px[j * c->w + i] = over(premul(color, hits / 16.0f), c->px[j * c->w + i]);
		}
	}
}

/* Coverage of a rounded rect whose bottom is open (title bars only round on top). */
static float rr_cov(int i, int j, float x0, float y0, float x1, float r) {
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

static uint32_t *utf8_to_32(const char *s, size_t *len) {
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

static void text(struct canvas *c, struct fcft_font *font, const char *s,
		int x, int baseline, int max_x, uint32_t color) {
	if (!font || !s || !*s) return;
	size_t len;
	uint32_t *u = utf8_to_32(s, &len);
	struct fcft_text_run *run = fcft_rasterize_text_run_utf32(font, len, u, FCFT_SUBPIXEL_NONE);
	free(u);
	if (!run) return;
	pixman_image_t *dst = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8,
		c->w, c->h, c->px, c->w * 4);
	pixman_region32_t clip;
	pixman_region32_init_rect(&clip, 0, 0, max_x > 0 ? max_x : 0, c->h);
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
}

void deco_init(struct xde_server *server) {
	fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
	char dir[512];
	const char *d = getenv("XDE_DATA_DIR");
	snprintf(dir, sizeof(dir), "%s/fonts", d ? d : XDE_DATADIR);
	FcInit();
	FcConfigAppFontAddDir(NULL, (const FcChar8 *)dir);
	const char *names[] = {"Segoe UI Variable Text", "Selawik", "sans-serif"};
	server->font = fcft_from_name(3, names, "pixelsize=12");
}

/* frame coords: x from the left edge of the content, y from the top of the title */
int deco_button_at(struct xde_toplevel *t, double fx, double fy) {
	if (!t->ssd || fy < 0 || fy >= XDE_TITLE_H) return -2;
	int w = t->xdg_toplevel->base->geometry.width;
	if (fx < 0 || fx >= w) return -2;
	int from_right = (int)((w - fx) / XDE_BTN_W);
	if (from_right == 0) return XDE_BTN_CLOSE;
	if (from_right == 1) return XDE_BTN_MAX;
	if (from_right == 2) return XDE_BTN_MIN;
	return XDE_BTN_NONE; /* plain title area */
}

static void draw_title(struct xde_toplevel *t, int w) {
	struct xde_server *s = t->server;
	struct xde_theme *th = &s->theme;
	bool active = s->focused == t;
	bool round = !t->maximized;
	int b = round ? 1 : 0;           /* border thickness inside the image */
	int W = w + 2 * b, H = XDE_TITLE_H + b;
	struct pixbuf *pb = pixbuf_create(W, H);
	struct canvas c = { pb->data, W, H };

	uint32_t bg = active ? th->title_active : th->title_inactive;
	uint32_t fg = active ? th->fg_active : th->fg_inactive;
	fill(&c, 0, 0, W, H, bg);

	for (int i = 0; i < 3; i++) {
		int bx = b + w - (3 - i) * XDE_BTN_W;
		bool hov = t->hover_btn == i, prs = t->press_btn == i && hov;
		uint32_t gc = fg;
		if (i == XDE_BTN_CLOSE && (hov || prs)) {
			fill(&c, bx, b, XDE_BTN_W, XDE_TITLE_H, prs ? th->close_press : th->close_hover);
			gc = th->close_fg;
		} else if (prs) {
			fill(&c, bx, b, XDE_BTN_W, XDE_TITLE_H, th->btn_press);
		} else if (hov) {
			fill(&c, bx, b, XDE_BTN_W, XDE_TITLE_H, th->btn_hover);
		}
		float cx = bx + XDE_BTN_W / 2.0f, cy = b + XDE_TITLE_H / 2.0f;
		if (i == XDE_BTN_MIN) {
			line(&c, cx - 5, cy + 0.5f, cx + 5, cy + 0.5f, 1, gc);
		} else if (i == XDE_BTN_MAX && !t->maximized) {
			float x0 = cx - 4.5f, y0 = cy - 4.5f, x1 = cx + 4.5f, y1 = cy + 4.5f;
			line(&c, x0, y0, x1, y0, 1, gc); line(&c, x1, y0, x1, y1, 1, gc);
			line(&c, x1, y1, x0, y1, 1, gc); line(&c, x0, y1, x0, y0, 1, gc);
		} else if (i == XDE_BTN_MAX) { /* restore: two overlapping squares */
			float x0 = cx - 4.5f, y0 = cy - 2.5f, x1 = cx + 2.5f, y1 = cy + 4.5f;
			line(&c, x0, y0, x1, y0, 1, gc); line(&c, x1, y0, x1, y1, 1, gc);
			line(&c, x1, y1, x0, y1, 1, gc); line(&c, x0, y1, x0, y0, 1, gc);
			line(&c, x0 + 2, y0 - 2, x1 + 2, y0 - 2, 1, gc);
			line(&c, x1 + 2, y0 - 2, x1 + 2, y1 - 2, 1, gc);
		} else {
			line(&c, cx - 5, cy - 5, cx + 5, cy + 5, 1, gc);
			line(&c, cx + 5, cy - 5, cx - 5, cy + 5, 1, gc);
		}
	}

	if (s->font) {
		int baseline = b + (XDE_TITLE_H - (s->font->ascent + s->font->descent)) / 2
			+ s->font->ascent;
		text(&c, s->font, t->xdg_toplevel->title, b + 12, baseline,
			b + w - 3 * XDE_BTN_W - 8, fg);
	}

	if (round) { /* rounded top corners + 1 px border */
		uint32_t bc = premul(active ? th->border_active : th->border_inactive, 1);
		float r = XDE_RADIUS;
		for (int j = 0; j < H; j++) {
			for (int i = 0; i < W; i++) {
				bool edge = j < r + 1 || i < r + 1 || i >= W - r - 1;
				if (!edge) continue;
				float outer = rr_cov(i, j, 0, 0, W, r);
				float inner = rr_cov(i, j, 1, 1, W - 1, r - 1);
				uint32_t *p = &c.px[j * W + i];
				*p = over(scale(bc, outer - inner), scale(*p, inner));
			}
		}
	}

	wlr_scene_buffer_set_buffer(t->title, &pb->base);
	wlr_buffer_drop(&pb->base);
	wlr_scene_node_set_position(&t->title->node, -b, -b);
}

void deco_update(struct xde_toplevel *t) {
	struct wlr_xdg_surface *base = t->xdg_toplevel->base;
	if (!base->initialized) return;
	struct wlr_box *g = &base->geometry;
	int th = t->ssd ? XDE_TITLE_H : 0;
	wlr_scene_node_set_position(&t->xdg_tree->node, -g->x, th - g->y);

	bool show = t->ssd;
	if (!t->title) {
		t->title = wlr_scene_buffer_create(t->scene_tree, NULL);
		wlr_scene_node_lower_to_bottom(&t->title->node);
	}
	wlr_scene_node_set_enabled(&t->title->node, show);

	struct xde_theme *thm = &t->server->theme;
	bool active = t->server->focused == t;
	bool borders = show && !t->maximized;
	uint32_t bcol = active ? thm->border_active : thm->border_inactive;
	float col[4] = { ((bcol >> 16) & 0xff) / 255.0f, ((bcol >> 8) & 0xff) / 255.0f,
		(bcol & 0xff) / 255.0f, 1 };
	int H = th + g->height;
	struct wlr_box boxes[4] = {
		{ -1, th, 1, H - th },          /* left, below the title */
		{ g->width, th, 1, H - th },    /* right */
		{ -1, H, g->width + 2, 1 },     /* bottom */
		{ 0, 0, 0, 0 },
	};
	for (int i = 0; i < 3; i++) {
		if (!t->border[i]) {
			t->border[i] = wlr_scene_rect_create(t->scene_tree, 1, 1, col);
		}
		wlr_scene_rect_set_color(t->border[i], col);
		wlr_scene_rect_set_size(t->border[i], boxes[i].width, boxes[i].height);
		wlr_scene_node_set_position(&t->border[i]->node, boxes[i].x, boxes[i].y);
		wlr_scene_node_set_enabled(&t->border[i]->node, borders);
	}
	if (!show) return;

	const char *title = t->xdg_toplevel->title ? t->xdg_toplevel->title : "";
	bool same_title = t->title_text && strcmp(t->title_text, title) == 0;
	if (t->title_w == g->width && t->title_active == active && same_title &&
			t->drawn_hover == t->hover_btn && t->drawn_press == t->press_btn &&
			t->drawn_max == t->maximized) {
		return;
	}
	t->title_w = g->width;
	t->title_active = active;
	t->drawn_hover = t->hover_btn;
	t->drawn_press = t->press_btn;
	t->drawn_max = t->maximized;
	free(t->title_text);
	t->title_text = strdup(title);
	draw_title(t, g->width);
}
