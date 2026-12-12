/* Server side decorations in the Windows 11 style: 32 px title bar with
 * 46 px caption buttons, 8 px rounded top corners and a 1 px border.
 * Drawn on the CPU into a small ARGB buffer, only when something changed
 * (width, focus, title, hovered or pressed button, theme). */
#include "xde.h"
#include "../common/paint.h"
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

void deco_init(struct xde_server *server) {
	const char *d = getenv("XDE_DATA_DIR");
	server->font = paint_font(d ? d : XDE_DATADIR, "pixelsize=12");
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
	paint_fill(&c, 0, 0, W, H, bg);

	for (int i = 0; i < 3; i++) {
		int bx = b + w - (3 - i) * XDE_BTN_W;
		bool hov = t->hover_btn == i, prs = t->press_btn == i && hov;
		uint32_t gc = fg;
		if (i == XDE_BTN_CLOSE && (hov || prs)) {
			paint_fill(&c, bx, b, XDE_BTN_W, XDE_TITLE_H, prs ? th->close_press : th->close_hover);
			gc = th->close_fg;
		} else if (prs) {
			paint_fill(&c, bx, b, XDE_BTN_W, XDE_TITLE_H, th->btn_press);
		} else if (hov) {
			paint_fill(&c, bx, b, XDE_BTN_W, XDE_TITLE_H, th->btn_hover);
		}
		float cx = bx + XDE_BTN_W / 2.0f, cy = b + XDE_TITLE_H / 2.0f;
		if (i == XDE_BTN_MIN) {
			paint_line(&c, cx - 5, cy + 0.5f, cx + 5, cy + 0.5f, 1, gc);
		} else if (i == XDE_BTN_MAX && !t->maximized) {
			float x0 = cx - 4.5f, y0 = cy - 4.5f, x1 = cx + 4.5f, y1 = cy + 4.5f;
			paint_line(&c, x0, y0, x1, y0, 1, gc); paint_line(&c, x1, y0, x1, y1, 1, gc);
			paint_line(&c, x1, y1, x0, y1, 1, gc); paint_line(&c, x0, y1, x0, y0, 1, gc);
		} else if (i == XDE_BTN_MAX) { /* restore: two overlapping squares */
			float x0 = cx - 4.5f, y0 = cy - 2.5f, x1 = cx + 2.5f, y1 = cy + 4.5f;
			paint_line(&c, x0, y0, x1, y0, 1, gc); paint_line(&c, x1, y0, x1, y1, 1, gc);
			paint_line(&c, x1, y1, x0, y1, 1, gc); paint_line(&c, x0, y1, x0, y0, 1, gc);
			paint_line(&c, x0 + 2, y0 - 2, x1 + 2, y0 - 2, 1, gc);
			paint_line(&c, x1 + 2, y0 - 2, x1 + 2, y1 - 2, 1, gc);
		} else {
			paint_line(&c, cx - 5, cy - 5, cx + 5, cy + 5, 1, gc);
			paint_line(&c, cx + 5, cy - 5, cx - 5, cy + 5, 1, gc);
		}
	}

	if (s->font) {
		int baseline = b + (XDE_TITLE_H - (s->font->ascent + s->font->descent)) / 2
			+ s->font->ascent;
		paint_text(&c, s->font, t->xdg_toplevel->title, b + 12, baseline,
			b + w - 3 * XDE_BTN_W - 8, fg);
	}

	if (round) { /* rounded top corners + 1 px border */
		uint32_t bc = premul(active ? th->border_active : th->border_inactive, 1);
		float r = XDE_RADIUS;
		for (int j = 0; j < H; j++) {
			for (int i = 0; i < W; i++) {
				bool edge = j < r + 1 || i < r + 1 || i >= W - r - 1;
				if (!edge) continue;
				float outer = paint_rr_cov(i, j, 0, 0, W, r);
				float inner = paint_rr_cov(i, j, 1, 1, W - 1, r - 1);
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
