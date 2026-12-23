/* Pointer extras: drag and drop between apps, pointer lock/confine and
 * relative motion (3D games; Xwayland asks for the same protocols). */
#include "xde.h"
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/util/region.h>

/* ---- drag and drop ---- */

static void drag_icon_place(struct xde_server *server) {
	if (server->drag_icon) wlr_scene_node_set_position(&server->drag_tree->node,
		(int)server->cursor->x, (int)server->cursor->y);
}

/* Motion while dragging: the seat grab turns enter/motion/leave into the
 * data-device events of whatever is under the mouse. */
void xde_drag_motion(struct xde_server *server, uint32_t time, struct wlr_surface *surface, double sx, double sy) {
	drag_icon_place(server);
	if (!surface) { wlr_seat_pointer_notify_clear_focus(server->seat); return; }
	wlr_seat_pointer_notify_enter(server->seat, surface, sx, sy);
	wlr_seat_pointer_notify_motion(server->seat, time, sx, sy);
}

void xde_drag_cancel(struct xde_server *server) {
	if (!server->drag) return;
	/* destroying the source tells its app "cancelled" and ends the grab;
	 * ending only the grab would leave that app waiting forever */
	if (server->drag->source) wlr_data_source_destroy(server->drag->source);
	else wlr_seat_pointer_end_grab(server->seat);
}

static void drag_icon_destroy(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, drag_icon_destroy);
	wl_list_remove(&server->drag_icon_destroy.link);
	server->drag_icon = NULL; /* wlroots removes its scene nodes itself */
}

static void drag_destroy(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, drag_destroy);
	wl_list_remove(&server->drag_destroy.link);
	server->drag = NULL;
	if (server->locked) return;
	/* focus changes were swallowed by the grab: catch up */
	if (!server->layer_kb) xde_kb_restore(server);
	xde_pointer_refresh(server);
}

static void start_drag(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, start_drag);
	struct wlr_drag *drag = data;
	server->drag = drag;
	server->grab_surf = NULL; /* the pointer no longer belongs to the pressed window */
	server->drag_destroy.notify = drag_destroy;
	wl_signal_add(&drag->events.destroy, &server->drag_destroy);
	xde_constraint_check(server);
	if (drag->icon && wlr_scene_drag_icon_create(server->drag_tree, drag->icon)) {
		server->drag_icon = drag->icon;
		server->drag_icon_destroy.notify = drag_icon_destroy;
		wl_signal_add(&drag->icon->events.destroy, &server->drag_icon_destroy);
		drag_icon_place(server);
	}
}

static void request_start_drag(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, request_start_drag);
	struct wlr_seat_request_start_drag_event *ev = data;
	/* only the window that really has the mouse button down may start one */
	if (!server->locked && !server->drag && server->cursor_mode == XDE_CURSOR_PASSTHROUGH &&
			wlr_seat_validate_pointer_grab_serial(server->seat, ev->origin, ev->serial)) {
		wlr_seat_start_pointer_drag(server->seat, ev->drag, ev->serial);
		xde_pointer_refresh(server);
		return;
	}
	if (ev->drag->source) wlr_data_source_destroy(ev->drag->source);
}

/* ---- pointer constraints ---- */

struct constraint {
	struct xde_server *server;
	struct wlr_pointer_constraint_v1 *wlr;
	struct wl_listener set_region, destroy;
};

static bool in_region(struct wlr_pointer_constraint_v1 *c, double sx, double sy) {
	return pixman_region32_contains_point(&c->region, (int)sx, (int)sy, NULL);
}

/* Put the cursor at a surface position without telling the client it moved. */
static void warp_on_surface(struct xde_server *server, double sx, double sy) {
	struct wlr_seat_pointer_state *ps = &server->seat->pointer_state;
	wlr_cursor_warp_closest(server->cursor, NULL, server->cursor->x - ps->sx + sx, server->cursor->y - ps->sy + sy);
	wlr_seat_pointer_warp(server->seat, sx, sy);
}

/* A game leaving mouse look says where its own cursor was drawn. */
static void apply_hint(struct xde_server *server, struct wlr_pointer_constraint_v1 *c) {
	if (c->type != WLR_POINTER_CONSTRAINT_V1_LOCKED || !c->current.cursor_hint.enabled ||
			server->locked || server->seat->pointer_state.focused_surface != c->surface) return;
	warp_on_surface(server, c->current.cursor_hint.x, c->current.cursor_hint.y);
}

/* The constraint counts only while its window is active and has the mouse, so
 * Alt+Tab, the Start menu, a drag or the lock screen always free the pointer. */
void xde_constraint_check(struct xde_server *server) {
	struct wlr_seat *seat = server->seat;
	if (!server->constraint && wl_list_empty(&server->constraints->constraints)) return;
	struct wlr_surface *ps = seat->pointer_state.focused_surface, *ks = seat->keyboard_state.focused_surface;
	struct wlr_pointer_constraint_v1 *want = NULL, *old = server->constraint;
	if (ps && ks && !server->locked && !server->drag && server->cursor_mode == XDE_CURSOR_PASSTHROUGH &&
			wlr_surface_get_root_surface(ps) == wlr_surface_get_root_surface(ks))
		want = wlr_pointer_constraints_v1_constraint_for_surface(server->constraints, ps, seat);
	if (want && want != old && !in_region(want, seat->pointer_state.sx, seat->pointer_state.sy)) want = NULL;
	if (want == old) return;
	server->constraint = want;
	if (old) {
		apply_hint(server, old);
		wlr_pointer_constraint_v1_send_deactivated(old); /* frees a oneshot one */
	}
	if (want) wlr_pointer_constraint_v1_send_activated(want);
}

static void constraint_set_region(struct wl_listener *l, void *data) {
	struct constraint *c = wl_container_of(l, c, set_region);
	struct xde_server *server = c->server;
	struct wlr_seat_pointer_state *ps = &server->seat->pointer_state;
	if (server->constraint != c->wlr) { xde_constraint_check(server); return; }
	/* the allowed area moved away from the cursor: bring it back inside */
	if (c->wlr->type != WLR_POINTER_CONSTRAINT_V1_CONFINED || in_region(c->wlr, ps->sx, ps->sy)) return;
	int n = 0;
	pixman_box32_t *b = pixman_region32_rectangles(&c->wlr->region, &n);
	if (n > 0) warp_on_surface(server, (b[0].x1 + b[0].x2) / 2.0, (b[0].y1 + b[0].y2) / 2.0);
}

static void constraint_destroy(struct wl_listener *l, void *data) {
	struct constraint *c = wl_container_of(l, c, destroy);
	if (c->server->constraint == c->wlr) {
		c->server->constraint = NULL;
		apply_hint(c->server, c->wlr);
	}
	wl_list_remove(&c->set_region.link);
	wl_list_remove(&c->destroy.link);
	free(c);
}

static void new_constraint(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, new_constraint);
	struct constraint *c = calloc(1, sizeof(*c));
	if (!c) return;
	c->server = server;
	c->wlr = data;
	c->set_region.notify = constraint_set_region;
	wl_signal_add(&c->wlr->events.set_region, &c->set_region);
	c->destroy.notify = constraint_destroy;
	wl_signal_add(&c->wlr->events.destroy, &c->destroy);
	xde_constraint_check(server);
}

static void kb_focus_change(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, kb_focus_change);
	xde_constraint_check(server);
}

/* ---- motion ---- */

/* Every relative mouse event comes through here. dx/dy have the user's
 * acceleration applied, udx/udy are what the mouse itself reported. */
void xde_pointer_move(struct xde_server *server, struct wlr_input_device *dev, uint32_t time,
		double dx, double dy, double udx, double udy) {
	xde_activity(server);
	if (!wl_list_empty(&server->relative->relative_pointers))
		wlr_relative_pointer_manager_v1_send_relative_motion(server->relative, server->seat,
			(uint64_t)time * 1000, dx, dy, udx, udy);
	struct wlr_pointer_constraint_v1 *c = server->constraint;
	server->desk_quiet = false; /* the frame event after this must go out */
	if (c && c->type == WLR_POINTER_CONSTRAINT_V1_LOCKED) return;
	if (c) {
		struct wlr_seat_pointer_state *ps = &server->seat->pointer_state;
		double x, y;
		if (wlr_region_confine(&c->region, ps->sx, ps->sy, ps->sx + dx, ps->sy + dy, &x, &y)) {
			dx = x - ps->sx;
			dy = y - ps->sy;
		}
	}
	wlr_cursor_move(server->cursor, dev, dx, dy);
	xde_process_motion(server, time);
}

/* before lock_init: the icon goes over everything except the lock screen */
void pointer_init(struct xde_server *server) {
	server->drag_tree = wlr_scene_tree_create(&server->scene->tree);
	server->constraints = wlr_pointer_constraints_v1_create(server->wl_display);
	server->new_constraint.notify = new_constraint;
	wl_signal_add(&server->constraints->events.new_constraint, &server->new_constraint);
	server->relative = wlr_relative_pointer_manager_v1_create(server->wl_display);
}

void pointer_seat_init(struct xde_server *server) {
	server->request_start_drag.notify = request_start_drag;
	wl_signal_add(&server->seat->events.request_start_drag, &server->request_start_drag);
	server->start_drag.notify = start_drag;
	wl_signal_add(&server->seat->events.start_drag, &server->start_drag);
	server->kb_focus_change.notify = kb_focus_change;
	wl_signal_add(&server->seat->keyboard_state.events.focus_change, &server->kb_focus_change);
}

void pointer_finish(struct xde_server *server) {
	wl_list_remove(&server->new_constraint.link);
	wl_list_remove(&server->request_start_drag.link);
	wl_list_remove(&server->start_drag.link);
	wl_list_remove(&server->kb_focus_change.link);
}
