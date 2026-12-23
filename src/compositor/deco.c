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
	if (!xde_has_title(t) || fy < 0 || fy >= XDE_TITLE_H) return -2;
	int w = tl_geo(t)->width;
	if (fx < 0 || fx >= w) return -2;
	int from_right = (int)((w - fx) / XDE_BTN_W);
	if (from_right == 0) return XDE_BTN_CLOSE;
	if (from_right == 1) return XDE_BTN_MAX;
	if (from_right == 2) return XDE_BTN_MIN;
	return XDE_BTN_NONE; /* plain title area */
}

/* scale of the sharpest screen the window touches (0 = plain 100%) */
static float scale_at(struct xde_server *s, const struct wlr_box *b) {
	float k = 1;
	struct xde_output *o;
	wl_list_for_each(o, &s->outputs, link) {
		struct wlr_box ob, hit;
		wlr_output_layout_get_box(s->output_layout, o->wlr_output, &ob);
		if (o->wlr_output->scale > k && wlr_box_intersection(&hit, &ob, b)) k = o->wlr_output->scale;
	}
	return k > 1 ? k : 0;
}
static float title_scale(struct xde_toplevel *t) {
	struct wlr_box b = { t->scene_tree->node.x, t->scene_tree->node.y, tl_geo(t)->width, XDE_TITLE_H + tl_geo(t)->height };
	return scale_at(t->server, &b);
}
/* moved to a screen with another scale, or the scale of the screen changed */
void deco_rescale(struct xde_toplevel *t) {
	if (t->title && tl_ready(t) && title_scale(t) != t->drawn_scale) deco_update(t);
}
static struct canvas canvas_scaled(int w, int h, float k) {
	struct canvas c = { .w = w, .h = h, .s = k, .pw = w, .ph = h };
	if (k > 0) { c.pw = (int)(w * k + 0.5f); c.ph = (int)(h * k + 0.5f); }
	return c;
}

static void draw_title(struct xde_toplevel *t, int w) {
	struct xde_server *s = t->server;
	struct xde_theme *th = &s->theme;
	bool active = s->focused == t;
	bool round = !t->maximized && !t->snap; /* snapped and maximized windows are square */
	int b = round ? 1 : 0;           /* border thickness inside the image */
	int W = w + 2 * b, H = XDE_TITLE_H + b;
	struct canvas c = canvas_scaled(W, H, t->drawn_scale);
	struct pixbuf *pb = pixbuf_create(c.pw, c.ph);
	c.px = pb->data;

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
		paint_text(&c, s->font, tl_title(t), b + 12, baseline,
			b + w - 3 * XDE_BTN_W - 8, fg);
	}

	if (round) { /* rounded top corners + 1 px border */
		uint32_t bc = premul(active ? th->border_active : th->border_inactive, 1);
		float k = paint_s(&c), r = XDE_RADIUS * k;
		for (int j = 0; j < c.ph; j++) {
			for (int i = 0; i < c.pw; i++) {
				bool edge = j < r + 1 || i < r + 1 || i >= c.pw - r - 1;
				if (!edge) continue;
				float outer = paint_rr_cov(i, j, 0, 0, c.pw, r);
				float inner = paint_rr_cov(i, j, k, k, c.pw - k, r - k);
				uint32_t *p = &c.px[j * c.pw + i];
				*p = over(scale(bc, outer - inner), scale(*p, inner));
			}
		}
	}

	wlr_scene_buffer_set_buffer(t->title, &pb->base);
	wlr_scene_buffer_set_dest_size(t->title, c.s > 0 ? W : 0, c.s > 0 ? H : 0);
	wlr_buffer_drop(&pb->base);
	wlr_scene_node_set_position(&t->title->node, -b, -b);
}

void deco_update(struct xde_toplevel *t) {
	if (!tl_ready(t) || !t->xdg_tree) return;
	struct wlr_box *g = tl_geo(t);
	int th = xde_has_title(t) ? XDE_TITLE_H : 0;
	/* wlr_scene_xdg_surface_create already removes the client shadow offset. */
	wlr_scene_node_set_position(&t->xdg_tree->node, 0, th);

	bool show = xde_has_title(t);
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

	float scale = title_scale(t);
	const char *title = tl_title(t) ? tl_title(t) : "";
	bool same_title = t->title_text && strcmp(t->title_text, title) == 0;
	if (t->title_w == g->width && t->title_active == active && same_title &&
			t->drawn_hover == t->hover_btn && t->drawn_press == t->press_btn &&
			t->drawn_max == t->maximized && t->drawn_snap == t->snap && t->drawn_scale == scale) {
		return;
	}
	t->title_w = g->width;
	t->title_active = active;
	t->drawn_hover = t->hover_btn;
	t->drawn_press = t->press_btn;
	t->drawn_max = t->maximized;
	t->drawn_snap = t->snap;
	t->drawn_scale = scale;
	free(t->title_text);
	t->title_text = strdup(title);
	draw_title(t, g->width);
}

/* ---- Alt+Tab switcher, Win11 look: blurred-free acrylic panel, one card per
 * window (app tile + title), the chosen one ringed in the accent color ---- */
#define SW_CW 176
#define SW_CH 132
#define SW_GAP 8
#define SW_PAD 16

static uint32_t sw_tile_color(const char *s) {
	/* same palette and hash as the taskbar tiles, so a window keeps its color */
	static const uint32_t pal[] = { 0xff0067c0, 0xff8a3ffc, 0xff107c10, 0xffc239b3,
		0xffca5010, 0xff038387, 0xff5c2e91, 0xffb4009e };
	uint32_t h = 5381;
	for (; s && *s; s++) h = h * 33 + (unsigned char)*s;
	return pal[h % 8];
}

void switcher_hide(struct xde_server *server) {
	if (server->switcher) wlr_scene_node_destroy(&server->switcher->node);
	server->switcher = NULL;
}

void switcher_draw(struct xde_server *server, struct wlr_box *on) {
	struct xde_theme *th = &server->theme;
	if (!server->font_big) {
		const char *d = getenv("XDE_DATA_DIR");
		server->font_big = paint_font(d ? d : XDE_DATADIR, "pixelsize=28:weight=semibold");
	}
	int n = server->sw_n;
	int maxn = (on->width - 2 * SW_PAD - 64) / (SW_CW + SW_GAP);
	if (maxn < 1) maxn = 1;
	int first = 0, shown = n < maxn ? n : maxn;
	if (server->sw_sel >= shown) first = server->sw_sel - shown + 1;
	int W = 2 * SW_PAD + shown * SW_CW + (shown - 1) * SW_GAP, H = 2 * SW_PAD + SW_CH;
	struct canvas c = canvas_scaled(W, H, scale_at(server, on));
	struct pixbuf *pb = pixbuf_create(c.pw, c.ph);
	c.px = pb->data;
	paint_rrect(&c, 0, 0, W, H, 8, premul(th->menu_border, 1));
	paint_rrect(&c, 1, 1, W - 2, H - 2, 7, premul(th->menu_bg, 0.97f));
	for (int i = 0; i < shown; i++) {
		struct xde_toplevel *t = server->sw_list[first + i];
		int x = SW_PAD + i * (SW_CW + SW_GAP), y = SW_PAD;
		bool sel = first + i == server->sw_sel;
		if (sel) {
			paint_rrect(&c, x - 3, y - 3, SW_CW + 6, SW_CH + 6, 9, premul(th->accent, 1));
			paint_rrect(&c, x, y, SW_CW, SW_CH, 6, premul(th->menu_bg, 1));
		}
		paint_rrect(&c, x + 2, y + 2, SW_CW - 4, SW_CH - 4, 5, premul(sel ? th->menu_sel : th->menu_field, 1));
		const char *app = tl_app_id(t) ? tl_app_id(t) : "";
		const char *title = tl_title(t) ? tl_title(t) : app;
		/* app tile with its initial, like the taskbar */
		int ts = 56, tx = x + (SW_CW - ts) / 2, ty = y + 18;
		char letter[8] = "?";
		const char *src = *app ? app : title;
		const char *dot = strrchr(src, '.');
		if (dot && dot[1]) src = dot + 1;
		paint_rrect(&c, tx, ty, ts, ts, 12, premul(sw_tile_color(src), t->minimized ? 0.55f : 1));
		if (*src) { letter[0] = (*src >= 'a' && *src <= 'z') ? *src - 32 : *src; letter[1] = 0; }
		int lw = paint_text_width(server->font_big, letter);
		paint_text(&c, server->font_big, letter, tx + (ts - lw) / 2, ty + ts / 2 + 10, tx + ts, 0xffffffff);
		/* title, cut with an ellipsis to fit the card */
		char buf[256];
		snprintf(buf, sizeof(buf), "%s", title);
		int maxw = SW_CW - 20;
		if (paint_text_width(server->font, buf) > maxw) {
			size_t len = strlen(buf);
			while (len > 1 && paint_text_width(server->font, buf) > maxw - 10) {
				do len--; while (len > 0 && ((unsigned char)buf[len] & 0xc0) == 0x80);
				buf[len] = 0;
			}
			strncat(buf, "…", sizeof(buf) - strlen(buf) - 1);
		}
		int tw = paint_text_width(server->font, buf);
		paint_text(&c, server->font, buf, x + (SW_CW - tw) / 2, y + SW_CH - 24, x + SW_CW - 8,
			premul(t->minimized ? th->bar_fg2 : th->bar_fg, 1));
	}
	switcher_hide(server);
	server->switcher = wlr_scene_buffer_create(server->layer_tree[3], &pb->base);
	if (c.s > 0) wlr_scene_buffer_set_dest_size(server->switcher, W, H);
	wlr_buffer_drop(&pb->base);
	wlr_scene_node_set_position(&server->switcher->node,
		on->x + (on->width - W) / 2, on->y + (on->height - H) / 2);
}
