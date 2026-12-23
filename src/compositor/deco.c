/* Server side decorations in the style of KDE's Breeze: 30 px title bar with the
 * app icon on the left, the title in the middle and round arrow buttons, 5 px
 * rounded top corners and a 1 px border.
 * Drawn on the CPU into a small ARGB buffer, only when something changed
 * (width, focus, title, hovered or pressed button, theme, icon). */
#include "xde.h"
#include "../common/look.h"
#include <drm_fourcc.h>
#include <fontconfig/fontconfig.h>
#include <math.h>
#include <sys/inotify.h>
#include <wlr/interfaces/wlr_buffer.h>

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

/* ---- app icons ----
 * xde-bar looks icons up anyway (themes, desktop files, SVG). It leaves the ready
 * pixels in $XDG_RUNTIME_DIR/xde-icons/APP_ID.argb, a 16 x 16 picture followed by
 * a 48 x 48 one, so the compositor needs no icon code and never waits on a disk. */
static bool icon_path(char *out, size_t n, const char *app_id) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (!rt || !app_id || !*app_id || *app_id == '.' || strchr(app_id, '/') || strlen(app_id) > 200) return false;
	return snprintf(out, n, "%s/xde-icons/%s.argb", rt, app_id) < (int)n;
}
/* side = 16 or 48; NULL when there is none (yet) */
static uint32_t *icon_read(const char *app_id, int side) {
	char p[700];
	if (!icon_path(p, sizeof(p), app_id)) return NULL;
	int fd = open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0) return NULL;
	size_t len = (size_t)side * side * 4;
	uint32_t *px = malloc(len);
	if (px && pread(fd, px, len, side == 16 ? 0 : 16 * 16 * 4) != (ssize_t)len) { free(px); px = NULL; }
	close(fd);
	return px;
}
static int icons_ready(int fd, uint32_t mask, void *data) {
	struct xde_server *server = data;
	char buf[4096] __attribute__((aligned(8)));
	ssize_t n;
	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		for (char *p = buf; p < buf + n;) {
			struct inotify_event *ev = (struct inotify_event *)p;
			p += sizeof(*ev) + ev->len;
			char *dot = ev->len ? strstr(ev->name, ".argb") : NULL;
			if (!dot || dot[5]) continue;
			*dot = 0;
			struct xde_toplevel *t;
			wl_list_for_each(t, &server->all_toplevels, all_link) {
				if (!tl_app_id(t) || strcmp(tl_app_id(t), ev->name)) continue;
				free(t->icon);
				t->icon = NULL;
				t->title_w = -1; /* redraw */
				deco_update(t);
			}
		}
	}
	return 0;
}

void deco_init(struct xde_server *server) {
	server->font = paint_font("pixelsize=13");
	const char *rt = getenv("XDG_RUNTIME_DIR");
	char dir[600];
	int fd = rt ? inotify_init1(IN_NONBLOCK | IN_CLOEXEC) : -1;
	if (fd < 0) return;
	snprintf(dir, sizeof(dir), "%s/xde-icons", rt);
	mkdir(dir, 0700);
	if (inotify_add_watch(fd, dir, IN_MOVED_TO) < 0) { close(fd); return; }
	wl_event_loop_add_fd(wl_display_get_event_loop(server->wl_display), fd, WL_EVENT_READABLE, icons_ready, server);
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

/* s cut with an ellipsis to at most maxw */
static void fit_text(struct fcft_font *f, char *s, size_t cap, int maxw) {
	if (paint_text_width(f, s) <= maxw) return;
	size_t len = strlen(s);
	int dots = paint_text_width(f, "…");
	while (len > 0 && paint_text_width(f, s) > maxw - dots) {
		do len--; while (len > 0 && ((unsigned char)s[len] & 0xc0) == 0x80);
		s[len] = 0;
	}
	if (len + 4 <= cap) strcat(s, "…");
}
/* same palette and hash as the taskbar tiles, so a window keeps its color */
static uint32_t tile_color(const char *s) {
	static const uint32_t pal[] = { 0xff2f7fb8, 0xff8a5cc7, 0xff2f9a5f, 0xffb0508f,
		0xffc8682c, 0xff2a8f92, 0xff6a5a9e, 0xffb84a5a };
	uint32_t h = 5381;
	for (; s && *s; s++) h = h * 33 + (unsigned char)*s;
	return pal[h % 8];
}
/* no icon: the first letter of the app on a colored tile */
static void draw_tile(struct canvas *c, struct fcft_font *f, struct xde_toplevel *t, int x, int y, int size) {
	const char *src = tl_app_id(t) && *tl_app_id(t) ? tl_app_id(t) : tl_title(t) ? tl_title(t) : "";
	const char *dot = strrchr(src, '.');
	if (dot && dot[1]) src = dot + 1;
	char letter[2] = { *src >= 'a' && *src <= 'z' ? *src - 32 : *src > ' ' && *src < 127 ? *src : '?', 0 };
	paint_rrect(c, x, y, size, size, size / 6.0f, tile_color(src));
	paint_text(c, f, letter, x + (size - paint_text_width(f, letter)) / 2, y + size / 2 + f->ascent / 2 - 1, x + size, 0xffffffff);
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
		bool hov = t->hover_btn == i, prs = t->press_btn == i && hov;
		float cx = b + w - (3 - i) * XDE_BTN_W + XDE_BTN_W / 2.0f, cy = b + XDE_TITLE_H / 2.0f;
		uint32_t gc = fg;
		if (hov) { /* a filled circle, the arrow is cut out of it */
			bool close = i == XDE_BTN_CLOSE;
			paint_dot(&c, cx, cy, 9, close ? (prs ? th->close_press : th->close_hover) : prs ? th->btn_press : th->btn_hover);
			gc = close ? th->close_fg : bg;
		}
		if (i == XDE_BTN_MIN) look_chevron(&c, cx, cy, 4.5f, 1, 1.3f, gc);
		else if (i == XDE_BTN_MAX && !t->maximized) look_chevron(&c, cx, cy, 4.5f, -1, 1.3f, gc);
		else if (i == XDE_BTN_MAX) { /* restore: a diamond */
			for (int k = 0; k < 4; k++) {
				static const int px[] = { 0, 1, 0, -1, 0 }, py[] = { -1, 0, 1, 0, -1 };
				paint_line(&c, cx + px[k] * 4.5f, cy + py[k] * 4.5f, cx + px[k + 1] * 4.5f, cy + py[k + 1] * 4.5f, 1.3f, gc);
			}
		} else {
			paint_line(&c, cx - 4, cy - 4, cx + 4, cy + 4, 1.3f, gc);
			paint_line(&c, cx + 4, cy - 4, cx - 4, cy + 4, 1.3f, gc);
		}
	}

	int right = 3 * XDE_BTN_W + 8, left = 32;
	if (s->font && w > right + left) {
		int iy = b + (XDE_TITLE_H - 16) / 2;
		if (!t->icon) t->icon = icon_read(tl_app_id(t), 16);
		if (t->icon && c.pw == W) paint_image(&c, b + 8, iy, 16, 16, t->icon, 16, 16);
		else {
			/* scaled screens shrink the big one, sharper than a stretched 16 */
			uint32_t *big = t->icon ? icon_read(tl_app_id(t), 48) : NULL;
			if (big) paint_image(&c, b + 8, iy, 16, 16, big, 48, 48);
			else draw_tile(&c, s->font, t, b + 8, iy, 16);
			free(big);
		}
		char text[512];
		snprintf(text, sizeof(text), "%s", tl_title(t) ? tl_title(t) : "");
		int room = w - left - right;
		fit_text(s->font, text, sizeof(text), room);
		int tw = paint_text_width(s->font, text), x = (w - tw) / 2;
		if (x + tw > w - right) x = w - right - tw; /* long title: beside the buttons */
		if (x < left) x = left;
		int baseline = b + (XDE_TITLE_H - (s->font->ascent + s->font->descent)) / 2 + s->font->ascent;
		paint_text(&c, s->font, text, b + x, baseline, b + w - right + 4, fg);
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

/* ---- Alt+Tab switcher: a flat panel, one card per window (icon + title) ---- */
#define SW_CW 176
#define SW_CH 120
#define SW_GAP 6
#define SW_PAD 12

void switcher_hide(struct xde_server *server) {
	if (server->switcher) wlr_scene_node_destroy(&server->switcher->node);
	server->switcher = NULL;
}

void switcher_draw(struct xde_server *server, struct wlr_box *on) {
	struct xde_theme *th = &server->theme;
	if (!server->font_big) server->font_big = paint_font("pixelsize=26:weight=semibold");
	if (!server->font || !server->font_big) return;
	int n = server->sw_n;
	int maxn = (on->width - 2 * SW_PAD - 64) / (SW_CW + SW_GAP);
	if (maxn < 1) maxn = 1;
	int first = 0, shown = n < maxn ? n : maxn;
	if (server->sw_sel >= shown) first = server->sw_sel - shown + 1;
	int W = 2 * SW_PAD + shown * SW_CW + (shown - 1) * SW_GAP, H = 2 * SW_PAD + SW_CH;
	struct canvas c = canvas_scaled(W, H, scale_at(server, on));
	struct pixbuf *pb = pixbuf_create(c.pw, c.ph);
	c.px = pb->data;
	look_panel(&c, 0, 0, W, H, th);
	for (int i = 0; i < shown; i++) {
		struct xde_toplevel *t = server->sw_list[first + i];
		int x = SW_PAD + i * (SW_CW + SW_GAP), y = SW_PAD, ix = x + (SW_CW - 48) / 2, iy = y + 20;
		if (first + i == server->sw_sel) look_sel(&c, x, y, SW_CW, SW_CH, th);
		uint32_t *icon = icon_read(tl_app_id(t), 48);
		if (icon) paint_image(&c, ix, iy, 48, 48, icon, 48, 48);
		else draw_tile(&c, server->font_big, t, ix, iy, 48);
		free(icon);
		if (t->minimized) paint_fill(&c, ix, iy, 48, 48, (th->menu_bg & 0xffffff) | 0x80000000);
		char buf[256];
		snprintf(buf, sizeof(buf), "%s", tl_title(t) ? tl_title(t) : tl_app_id(t) ? tl_app_id(t) : "");
		fit_text(server->font, buf, sizeof(buf), SW_CW - 20);
		paint_text(&c, server->font, buf, x + (SW_CW - paint_text_width(server->font, buf)) / 2, y + SW_CH - 18, x + SW_CW - 8,
			premul(t->minimized ? th->bar_fg2 : th->bar_fg, 1));
	}
	switcher_hide(server);
	server->switcher = wlr_scene_buffer_create(server->layer_tree[3], &pb->base);
	if (c.s > 0) wlr_scene_buffer_set_dest_size(server->switcher, W, H);
	wlr_buffer_drop(&pb->base);
	wlr_scene_node_set_position(&server->switcher->node,
		on->x + (on->width - W) / 2, on->y + (on->height - H) / 2);
}
