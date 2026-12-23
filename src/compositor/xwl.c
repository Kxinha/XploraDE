/* X11 apps through Xwayland, started lazily: nothing runs (and nothing is
 * paid for) until the first X client connects to $DISPLAY. Managed X windows
 * become normal xde_toplevels (same frame, taskbar, snap, fullscreen paths);
 * override redirect ones (menus, tooltips) sit unframed above the windows. */
#include "xde.h"
#include <wlr/render/pixman.h>
#include <xcb/xcb_ewmh.h>
#include <png.h>
#include <sys/stat.h>
#ifndef XDE_LIBEXECDIR
#define XDE_LIBEXECDIR "/usr/lib"
#endif

/* ---------- toplevel ops for both kinds ---------- */
static void xw_send(struct xde_toplevel *t, int w, int h) {
	struct wlr_xwayland_surface *x = t->xw;
	int th = xde_has_title(t) ? XDE_TITLE_H : 0;
	int nx = t->scene_tree->node.x, ny = t->scene_tree->node.y + th;
	if (w <= 0) w = x->width;
	if (h <= 0) h = x->height;
	if (w <= 0 || h <= 0) return;
	if (nx == x->x && ny == x->y && w == x->width && h == x->height) return;
	wlr_xwayland_surface_configure(x, nx, ny, w, h);
}

void tl_move(struct xde_toplevel *t, int x, int y) {
	wlr_scene_node_set_position(&t->scene_tree->node, x, y);
	deco_rescale(t);
	if (t->xw) xw_send(t, 0, 0); /* X clients place menus from their root coords */
}
void tl_set_size(struct xde_toplevel *t, int w, int h) {
	if (t->xw) xw_send(t, w, h);
	else wlr_xdg_toplevel_set_size(t->xdg_toplevel, w, h);
}
void tl_set_activated(struct xde_toplevel *t, bool on) {
	if (!t->xw) { wlr_xdg_toplevel_set_activated(t->xdg_toplevel, on); return; }
	wlr_xwayland_surface_activate(t->xw, on);
	if (on) wlr_xwayland_surface_restack(t->xw, NULL, XCB_STACK_MODE_ABOVE);
}
void tl_set_maximized(struct xde_toplevel *t, bool on) {
	if (t->xw) wlr_xwayland_surface_set_maximized(t->xw, on, on);
	else wlr_xdg_toplevel_set_maximized(t->xdg_toplevel, on);
}
void tl_set_fullscreen(struct xde_toplevel *t, bool on) {
	if (t->xw) wlr_xwayland_surface_set_fullscreen(t->xw, on);
	else wlr_xdg_toplevel_set_fullscreen(t->xdg_toplevel, on);
}
void tl_set_tiled(struct xde_toplevel *t, uint32_t edges) {
	if (!t->xw) wlr_xdg_toplevel_set_tiled(t->xdg_toplevel, edges);
}
void tl_send_close(struct xde_toplevel *t) {
	if (t->xw) wlr_xwayland_surface_close(t->xw);
	else wlr_xdg_toplevel_send_close(t->xdg_toplevel);
}
void tl_schedule(struct xde_toplevel *t) {
	if (!t->xw) wlr_xdg_surface_schedule_configure(t->xdg_toplevel->base);
}

/* The window's own icon (_NET_WM_ICON) for the taskbar: X games and Wine
 * apps have no desktop file. Saved once per WM class as
 * $XDG_RUNTIME_DIR/xde-icons/CLASS.png; xde-bar falls back to it. */
void xwl_save_icon(struct xde_toplevel *t) {
	const char *rt = getenv("XDG_RUNTIME_DIR"), *cls = t->xw->class;
	if (!rt || !cls || !*cls || strlen(cls) > 200) return;
	char dir[512], path[800], tmp[820], name[256];
	snprintf(name, sizeof(name), "%s", cls);
	for (char *p = name; *p; p++) if (*p == '/' || *p == '\\') *p = '_';
	if (name[0] == '.') name[0] = '_';
	snprintf(dir, sizeof(dir), "%s/xde-icons", rt);
	snprintf(path, sizeof(path), "%s/%s.png", dir, name);
	if (access(path, F_OK) == 0) return;
	xcb_ewmh_get_wm_icon_reply_t r;
	if (!wlr_xwayland_surface_fetch_icon(t->xw, &r)) return;
	xcb_ewmh_wm_icon_iterator_t it = xcb_ewmh_get_wm_icon_iterator(&r);
	uint32_t bw = 0, bh = 0, *best = NULL;
	for (; it.rem; xcb_ewmh_get_wm_icon_next(&it)) {
		uint32_t w = it.width, h = it.height;
		if (!w || !h || w > 512 || h > 512) continue;
		/* smallest at least 48 px, else the biggest there is */
		bool better = !best || (bw < 48 ? w > bw : (w >= 48 && w < bw));
		if (better) { bw = w; bh = h; best = it.data; }
	}
	if (best) {
		mkdir(dir, 0700);
		snprintf(tmp, sizeof(tmp), "%s.tmp%d", path, (int)getpid());
		png_image img = { .version = PNG_IMAGE_VERSION, .width = bw, .height = bh,
			.format = PNG_FORMAT_BGRA };
		/* CARDINALs are 0xAARRGGBB with straight alpha: BGRA bytes in memory */
		if (png_image_write_to_file(&img, tmp, 0, best, (png_int_32)(bw * 4), NULL)) rename(tmp, path);
		else unlink(tmp);
	}
	xcb_ewmh_get_wm_icon_reply_wipe(&r);
}

/* ---------- managed X windows ---------- */
static bool wants_frame(struct wlr_xwayland_surface *x) {
	return x->decorations == WLR_XWAYLAND_SURFACE_DECORATIONS_ALL;
}

static void xw_commit(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, commit);
	bool ssd = wants_frame(t->xw);
	if (ssd != t->ssd) t->ssd = ssd;
	deco_update(t);
}

static void xw_associate(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, xw_associate);
	struct wlr_surface *s = t->xw->surface;
	t->xdg_tree = wlr_scene_subsurface_tree_create(t->scene_tree, s);
	t->ssd = wants_frame(t->xw);
	t->map.notify = xde_toplevel_map;
	wl_signal_add(&s->events.map, &t->map);
	t->unmap.notify = xde_toplevel_unmap;
	wl_signal_add(&s->events.unmap, &t->unmap);
	t->commit.notify = xw_commit;
	wl_signal_add(&s->events.commit, &t->commit);
}

static void xw_dissociate(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, xw_dissociate);
	wl_list_remove(&t->map.link); wl_list_init(&t->map.link);
	wl_list_remove(&t->unmap.link); wl_list_init(&t->unmap.link);
	wl_list_remove(&t->commit.link); wl_list_init(&t->commit.link);
	if (t->xdg_tree) { wlr_scene_node_destroy(&t->xdg_tree->node); t->xdg_tree = NULL; }
}

static void xw_req_configure(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, xw_req_configure);
	struct wlr_xwayland_surface_configure_event *ev = data;
	if (!t->xw->surface || !t->xw->surface->mapped) {
		/* before map the app decides its size and spot; map centers it anyway */
		wlr_xwayland_surface_configure(t->xw, ev->x, ev->y, ev->width, ev->height);
		return;
	}
	if (t->maximized || t->fullscreen) { xw_send(t, 0, 0); return; }
	xw_send(t, ev->width, ev->height);
}

static void xw_req_activate(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, xw_req_activate);
	if (t->xw->surface && t->xw->surface->mapped) xde_focus(t);
}

static void xw_req_resize(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, request_resize);
	struct wlr_xwayland_resize_event *ev = data;
	xde_begin_resize(t, ev->edges);
}

static void new_managed(struct xde_server *server, struct wlr_xwayland_surface *x) {
	struct xde_toplevel *t = calloc(1, sizeof(*t));
	t->server = server;
	t->xw = x;
	x->data = t;
	t->hover_btn = t->press_btn = XDE_BTN_NONE;
	t->title_w = -1;
	t->scene_tree = wlr_scene_tree_create(server->windows);
	t->scene_tree->node.data = t;
	wl_list_insert(&server->all_toplevels, &t->all_link);
	wl_list_init(&t->map.link);
	wl_list_init(&t->unmap.link);
	wl_list_init(&t->commit.link);
#define ON(sig, field, fn) t->field.notify = fn; wl_signal_add(&x->events.sig, &t->field)
	ON(associate, xw_associate, xw_associate);
	ON(dissociate, xw_dissociate, xw_dissociate);
	ON(destroy, destroy, xde_toplevel_destroy);
	ON(request_configure, xw_req_configure, xw_req_configure);
	ON(request_activate, xw_req_activate, xw_req_activate);
	ON(request_move, request_move, xde_toplevel_request_move);
	ON(request_resize, request_resize, xw_req_resize);
	ON(request_maximize, request_maximize, xde_toplevel_request_maximize);
	ON(request_fullscreen, request_fullscreen, xde_toplevel_request_fullscreen);
	ON(request_minimize, request_minimize, xde_toplevel_request_minimize);
	ON(set_title, set_title, xde_toplevel_set_title);
	ON(set_class, set_app_id, xde_toplevel_set_app_id);
#undef ON
}

/* ---------- unmanaged (override redirect): menus, tooltips, drag icons ---------- */
struct unmanaged {
	struct wlr_xwayland_surface *x;
	struct wlr_scene_tree *tree;
	struct xde_server *server;
	struct wl_listener associate, dissociate, map, unmap, set_geometry, req_configure, destroy;
};

static void um_map(struct wl_listener *l, void *data) {
	struct unmanaged *u = wl_container_of(l, u, map);
	u->tree = wlr_scene_subsurface_tree_create(u->server->unmanaged, u->x->surface);
	wlr_scene_node_set_position(&u->tree->node, u->x->x, u->x->y);
}
static void um_unmap(struct wl_listener *l, void *data) {
	struct unmanaged *u = wl_container_of(l, u, unmap);
	if (u->tree) wlr_scene_node_destroy(&u->tree->node);
	u->tree = NULL;
}
static void um_associate(struct wl_listener *l, void *data) {
	struct unmanaged *u = wl_container_of(l, u, associate);
	u->map.notify = um_map;
	wl_signal_add(&u->x->surface->events.map, &u->map);
	u->unmap.notify = um_unmap;
	wl_signal_add(&u->x->surface->events.unmap, &u->unmap);
}
static void um_dissociate(struct wl_listener *l, void *data) {
	struct unmanaged *u = wl_container_of(l, u, dissociate);
	wl_list_remove(&u->map.link); wl_list_init(&u->map.link);
	wl_list_remove(&u->unmap.link); wl_list_init(&u->unmap.link);
}
static void um_set_geometry(struct wl_listener *l, void *data) {
	struct unmanaged *u = wl_container_of(l, u, set_geometry);
	if (u->tree) wlr_scene_node_set_position(&u->tree->node, u->x->x, u->x->y);
}
static void um_req_configure(struct wl_listener *l, void *data) {
	struct unmanaged *u = wl_container_of(l, u, req_configure);
	struct wlr_xwayland_surface_configure_event *ev = data;
	wlr_xwayland_surface_configure(u->x, ev->x, ev->y, ev->width, ev->height);
}
static void um_destroy(struct wl_listener *l, void *data) {
	struct unmanaged *u = wl_container_of(l, u, destroy);
	if (u->tree) wlr_scene_node_destroy(&u->tree->node);
	wl_list_remove(&u->associate.link);
	wl_list_remove(&u->dissociate.link);
	wl_list_remove(&u->map.link);
	wl_list_remove(&u->unmap.link);
	wl_list_remove(&u->set_geometry.link);
	wl_list_remove(&u->req_configure.link);
	wl_list_remove(&u->destroy.link);
	free(u);
}

static void new_unmanaged(struct xde_server *server, struct wlr_xwayland_surface *x) {
	struct unmanaged *u = calloc(1, sizeof(*u));
	u->x = x;
	u->server = server;
	wl_list_init(&u->map.link);
	wl_list_init(&u->unmap.link);
#define ON(sig, field, fn) u->field.notify = fn; wl_signal_add(&x->events.sig, &u->field)
	ON(associate, associate, um_associate);
	ON(dissociate, dissociate, um_dissociate);
	ON(set_geometry, set_geometry, um_set_geometry);
	ON(request_configure, req_configure, um_req_configure);
	ON(destroy, destroy, um_destroy);
#undef ON
}

static void new_surface(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, new_xw_surface);
	struct wlr_xwayland_surface *x = data;
	if (x->override_redirect) new_unmanaged(server, x);
	else new_managed(server, x);
}

/* Programs that pick no cursor of their own show the one of the X root window
 * (Minecraft and every other GLFW game do). The X server starts with it hidden,
 * and then has a tiny X: giving it our arrow is the window manager's job. wlroots
 * keeps the picture for the next time Xwayland starts. */
void xwl_cursor(struct xde_server *server) {
	if (!server->xwayland || !server->cursor_mgr || !wlr_xcursor_manager_load(server->cursor_mgr, 1)) return;
	struct wlr_xcursor *c = wlr_xcursor_manager_get_xcursor(server->cursor_mgr, "default", 1);
	if (!c) return;
	struct wlr_xcursor_image *im = c->images[0];
	struct wlr_buffer *buf = wlr_xcursor_image_get_buffer(im);
	if (buf) wlr_xwayland_set_cursor(server->xwayland, buf, im->hotspot_x, im->hotspot_y);
}

static void xw_ready(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, xw_ready);
	wlr_xwayland_set_seat(server->xwayland, server->seat);
}

void xwl_init(struct xde_server *server) {
	if (getenv("XDE_NO_XWAYLAND")) return;
	server->unmanaged = wlr_scene_tree_create(&server->scene->tree);
	/* we draw with pixman = no hardware GL here: glamor in Xwayland would only be llvmpipe */
	if (!getenv("WLR_XWAYLAND") && wlr_renderer_is_pixman(server->renderer)) {
		const char *w = getenv("XDE_XWAYLAND_NOGL");
		if (!w) w = XDE_LIBEXECDIR "/xde-xwayland-nogl";
		if (access(w, X_OK) == 0) setenv("WLR_XWAYLAND", w, 1);
	}
	server->xwayland = wlr_xwayland_create(server->wl_display, server->compositor, true);
	if (!server->xwayland) { wlr_log(WLR_ERROR, "Xwayland unavailable: X11 apps will not open"); return; }
	server->new_xw_surface.notify = new_surface;
	wl_signal_add(&server->xwayland->events.new_surface, &server->new_xw_surface);
	server->xw_ready.notify = xw_ready;
	wl_signal_add(&server->xwayland->events.ready, &server->xw_ready);
	setenv("DISPLAY", server->xwayland->display_name, true);
}

void xwl_finish(struct xde_server *server) {
	if (!server->xwayland) return;
	wl_list_remove(&server->new_xw_surface.link);
	wl_list_remove(&server->xw_ready.link);
	wlr_xwayland_destroy(server->xwayland);
	server->xwayland = NULL;
}
