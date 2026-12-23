/* Session lock (ext-session-lock-v1). The compositor owns the security:
 * from the moment a lock starts until the locker says unlock_and_destroy,
 * an opaque cover sits above every window and layer, and input only reaches
 * lock surfaces. If the locker dies without unlocking (crash, kill), the
 * session STAYS locked behind the cover and a new locker is started. */
#include "xde.h"
#include <signal.h>
#include <wlr/types/wlr_session_lock_v1.h>

struct lock_surf {
	struct xde_server *server;
	struct wlr_session_lock_surface_v1 *ls;
	struct wlr_scene_tree *tree;
	struct wl_listener map, destroy;
};

static void respawn_locker(struct xde_server *server) {
	time_t now = time(NULL);
	if (now - server->lock_spawned < 1) return; /* at most one per second */
	server->lock_spawned = now;
	const char *cmd = getenv("XDE_LOCKER");
	if (!cmd || !*cmd) cmd = "xde-lock";
	if (fork() == 0) {
		xde_child_signals();
		setsid();
		execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
		_exit(127);
	}
}

static int respawn_timer(void *data) {
	struct xde_server *server = data;
	if (server->locked && !server->lock) {
		respawn_locker(server);
		wl_event_source_timer_update(server->lock_timer, 2000); /* keep trying */
	}
	return 0;
}

bool xde_lock_surface(struct wlr_surface *s) {
	return s && wlr_session_lock_surface_v1_try_from_wlr_surface(s) != NULL;
}

/* keyboard goes to the lock surface on the cursor's screen, else the first one */
static void lock_focus(struct xde_server *server) {
	if (!server->lock) { wlr_seat_keyboard_notify_clear_focus(server->seat); return; }
	struct wlr_output *out = wlr_output_layout_output_at(server->output_layout,
		server->cursor->x, server->cursor->y);
	struct wlr_session_lock_surface_v1 *ls, *pick = NULL;
	wl_list_for_each(ls, &server->lock->surfaces, link) {
		if (!ls->surface->mapped) continue;
		if (!pick || ls->output == out) pick = ls;
	}
	if (pick) xde_kb_enter(server, pick->surface);
	else wlr_seat_keyboard_notify_clear_focus(server->seat);
}

static void surf_map(struct wl_listener *l, void *data) {
	struct lock_surf *s = wl_container_of(l, s, map);
	lock_focus(s->server);
}

static void surf_destroy(struct wl_listener *l, void *data) {
	struct lock_surf *s = wl_container_of(l, s, destroy);
	wl_list_remove(&s->map.link);
	wl_list_remove(&s->destroy.link);
	wlr_scene_node_destroy(&s->tree->node);
	free(s);
}

static void new_surface(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, lock_new_surface);
	struct wlr_session_lock_surface_v1 *ls = data;
	xde_surface_scale(ls->surface, ls->output);
	struct lock_surf *s = calloc(1, sizeof(*s));
	s->server = server;
	s->ls = ls;
	s->tree = wlr_scene_subsurface_tree_create(server->lock_tree, ls->surface);
	struct wlr_box ob;
	wlr_output_layout_get_box(server->output_layout, ls->output, &ob);
	wlr_scene_node_set_position(&s->tree->node, ob.x, ob.y);
	wlr_session_lock_surface_v1_configure(ls, ob.width, ob.height);
	s->map.notify = surf_map;
	wl_signal_add(&ls->surface->events.map, &s->map);
	s->destroy.notify = surf_destroy;
	wl_signal_add(&ls->events.destroy, &s->destroy);
}

static void lock_detach(struct xde_server *server) {
	wl_list_remove(&server->lock_new_surface.link);
	wl_list_remove(&server->lock_unlock.link);
	wl_list_remove(&server->lock_destroy.link);
	server->lock = NULL;
}

static void on_unlock(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, lock_unlock);
	lock_detach(server);
	server->locked = false;
	wlr_scene_node_set_enabled(&server->lock_cover->node, false);
	wlr_log(WLR_INFO, "session unlocked");
	if (server->greeter) { /* login done: greetd starts the real session after we leave */
		wl_display_terminate(server->wl_display);
		return;
	}
	xde_kb_restore(server);
}

static void on_destroy(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, lock_destroy);
	lock_detach(server);
	/* destroyed without unlock: the locker died. Stay locked, start another. */
	wlr_log(WLR_ERROR, "locker went away while locked: session stays locked");
	wlr_seat_keyboard_notify_clear_focus(server->seat);
	wl_event_source_timer_update(server->lock_timer, 300);
}

static void new_lock(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, new_lock);
	struct wlr_session_lock_v1 *lock = data;
	if (server->lock) { /* one locker at a time: the newcomer gets finished */
		wlr_session_lock_v1_destroy(lock);
		return;
	}
	server->lock = lock;
	server->locked = true;
	server->lock_new_surface.notify = new_surface;
	wl_signal_add(&lock->events.new_surface, &server->lock_new_surface);
	server->lock_unlock.notify = on_unlock;
	wl_signal_add(&lock->events.unlock, &server->lock_unlock);
	server->lock_destroy.notify = on_destroy;
	wl_signal_add(&lock->events.destroy, &server->lock_destroy);
	/* cover everything first, then tell the client it is locked */
	struct wlr_box all;
	wlr_output_layout_get_box(server->output_layout, NULL, &all);
	wlr_scene_node_set_position(&server->lock_cover->node, all.x, all.y);
	wlr_scene_rect_set_size(server->lock_cover, all.width > 0 ? all.width : 16384,
		all.height > 0 ? all.height : 16384);
	wlr_scene_node_set_enabled(&server->lock_cover->node, true);
	wlr_scene_node_raise_to_top(&server->lock_tree->node);
	if (server->switching) switcher_hide(server), server->switching = false;
	xde_drag_cancel(server);
	wlr_seat_keyboard_notify_clear_focus(server->seat);
	wlr_seat_pointer_notify_clear_focus(server->seat);
	server->layer_kb = NULL;
	wlr_session_lock_v1_send_locked(lock);
	wlr_log(WLR_INFO, "session locked");
}

/* pointer while locked: only lock surfaces */
void xde_lock_pointer(struct xde_server *server, uint32_t time) {
	double sx, sy;
	struct wlr_scene_node *n = wlr_scene_node_at(&server->lock_tree->node,
		server->cursor->x, server->cursor->y, &sx, &sy);
	struct wlr_surface *surface = NULL;
	if (n && n->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_surface *ss = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(n));
		if (ss && xde_lock_surface(ss->surface)) surface = ss->surface;
	}
	wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
	if (!surface) { wlr_seat_pointer_clear_focus(server->seat); return; }
	wlr_seat_pointer_notify_enter(server->seat, surface, sx, sy);
	wlr_seat_pointer_notify_motion(server->seat, time, sx, sy);
}

/* screens changed while locked: keep the cover over all of them */
void xde_lock_layout(struct xde_server *server) {
	if (!server->locked) return;
	struct wlr_box all;
	wlr_output_layout_get_box(server->output_layout, NULL, &all);
	wlr_scene_node_set_position(&server->lock_cover->node, all.x, all.y);
	wlr_scene_rect_set_size(server->lock_cover, all.width, all.height);
}

/* greeter mode: locked from the first frame, the greeter is the locker */
void xde_lock_greeter(struct xde_server *server) {
	server->locked = true;
	wlr_scene_node_set_enabled(&server->lock_cover->node, true);
	wlr_scene_node_raise_to_top(&server->lock_tree->node);
	xde_lock_layout(server);
	wl_event_source_timer_update(server->lock_timer, 1);
}

void xde_lock_now(struct xde_server *server) {
	if (!server->locked) respawn_locker(server);
}

void lock_init(struct xde_server *server) {
	server->lock_mgr = wlr_session_lock_manager_v1_create(server->wl_display);
	server->new_lock.notify = new_lock;
	wl_signal_add(&server->lock_mgr->events.new_lock, &server->new_lock);
	server->lock_tree = wlr_scene_tree_create(&server->scene->tree);
	float c[4] = { 0.02f, 0.03f, 0.06f, 1 };
	server->lock_cover = wlr_scene_rect_create(server->lock_tree, 16384, 16384, c);
	wlr_scene_node_set_enabled(&server->lock_cover->node, false);
	server->lock_timer = wl_event_loop_add_timer(wl_display_get_event_loop(server->wl_display),
		respawn_timer, server);
}
