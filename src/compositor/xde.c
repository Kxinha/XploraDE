#include <errno.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <signal.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <fcntl.h>
#include <signal.h>
#include "xde.h"
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <math.h>
#include <wlr/backend/libinput.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_ext_data_control_v1.h>

void xde_kb_enter(struct xde_server *server, struct wlr_surface *surface) {
	/* locked: nothing but the lock screen may ever get the keyboard */
	if (server->locked && surface && !xde_lock_surface(surface)) return;
	if (!server->locked && server->layer_excl) surface = server->layer_excl;
	struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
	if (!surface) {
		wlr_seat_keyboard_notify_clear_focus(server->seat);
	} else if (kb) {
		wlr_seat_keyboard_notify_enter(server->seat, surface,
			kb->keycodes, kb->num_keycodes, &kb->modifiers);
	} else {
		wlr_seat_keyboard_notify_enter(server->seat, surface, NULL, 0, NULL);
	}
}

void xde_kb_restore(struct xde_server *server) {
	server->layer_kb = NULL;
	if (server->locked) return;
	xde_kb_enter(server, server->focused ?
		tl_surface(server->focused) : server->desktop_kb);
}

/* Click on the desktop: no window stays active and the
 * desktop (icons, F2, Delete...) gets the keyboard. */
static void focus_desktop(struct xde_server *server, struct wlr_surface *s) {
	struct xde_toplevel *prev = server->focused;
	if (prev) {
		tl_set_activated(prev, false);
		if (prev->ftl) wlr_foreign_toplevel_handle_v1_set_activated(prev->ftl, false);
		server->focused = NULL;
		deco_update(prev);
	}
	server->layer_kb = NULL;
	server->desktop_kb = s;
	xde_kb_enter(server, s);
}

static void focus_toplevel(struct xde_toplevel *toplevel) {
	if (toplevel == NULL) {
		return;
	}
	struct xde_server *server = toplevel->server;
	if (server->locked) return;
	if (toplevel->ws != server->ws) ws_switch(server, toplevel->ws);
	struct xde_toplevel *prev = server->focused;
	if (toplevel->minimized) {
		toplevel->minimized = false;
		if (toplevel->xw) wlr_xwayland_surface_set_minimized(toplevel->xw, false);
		if (toplevel->ftl) wlr_foreign_toplevel_handle_v1_set_minimized(toplevel->ftl, false);
		ws_show(toplevel);
	}
	/* Raise even when already focused (click on the active window). */
	wlr_scene_node_raise_to_top(&toplevel->scene_tree->node);
	wl_list_remove(&toplevel->link);
	wl_list_insert(&server->toplevels, &toplevel->link);
	if (prev == toplevel) {
		if (server->layer_kb) xde_kb_restore(server); /* click a window closes the menu */
		return;
	}
	server->layer_kb = NULL;
	if (prev) {
		tl_set_activated(prev, false);
		if (prev->ftl) wlr_foreign_toplevel_handle_v1_set_activated(prev->ftl, false);
	}
	server->focused = toplevel;
	if (toplevel->ftl) wlr_foreign_toplevel_handle_v1_set_activated(toplevel->ftl, true);
	tl_set_activated(toplevel, true);
	if (prev) deco_update(prev);
	deco_update(toplevel);
	xde_kb_enter(server, tl_surface(toplevel));
}

static void switcher_end(struct xde_server *server, bool commit);
static void keyboard_handle_modifiers(
		struct wl_listener *listener, void *data) {
	/* This event is raised when a modifier key, such as shift or alt, is
	 * pressed. We simply communicate this to the client. */
	struct xde_keyboard *keyboard =
		wl_container_of(listener, keyboard, modifiers);
	/*
	 * A seat can only have one keyboard, but this is a limitation of the
	 * Wayland protocol - not wlroots. We assign all connected keyboards to the
	 * same seat. You can swap out the underlying wlr_keyboard like this and
	 * wlr_seat handles this transparently.
	 */
	struct xde_server *server = keyboard->server;
	if (server->switching && !(wlr_keyboard_get_modifiers(keyboard->wlr_keyboard) & WLR_MODIFIER_ALT))
		switcher_end(server, true);
	wlr_seat_set_keyboard(keyboard->server->seat, keyboard->wlr_keyboard);
	/* Send modifiers to the client. */
	wlr_seat_keyboard_notify_modifiers(keyboard->server->seat,
		&keyboard->wlr_keyboard->modifiers);
}

static void bar_send(const char *cmd) {
	char path[512];
	const char *rt = getenv("XDG_RUNTIME_DIR");
	snprintf(path, sizeof(path), "%s/xde-bar.ctl", rt ? rt : "/tmp");
	int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		(void)!write(fd, cmd, strlen(cmd));
		close(fd);
	}
}

static void spawn(const char *cmd);
/* only we know which screen the mouse is on */
static void spawn_shot(struct xde_server *server) {
	struct wlr_output *wo = wlr_output_layout_output_at(server->output_layout, server->cursor->x, server->cursor->y);
	char cmd[200];
	snprintf(cmd, sizeof(cmd), "XDE_SHOT_OUTPUT='%.60s' exec ${XDE_SHOT:-xde-shot}", wo && !strchr(wo->name, '\'') ? wo->name : "");
	spawn(cmd);
}
static void spawn(const char *cmd) {
	if (fork() == 0) {
		xde_child_signals();
		setsid();
		execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
		_exit(127);
	}
}

static struct wlr_box frame_box(struct xde_toplevel *t);
static int frame_th(struct xde_toplevel *t);
static void toggle_maximize(struct xde_toplevel *t, const struct wlr_box *on);
static void focus_next(struct xde_server *server);

/* usable area of the screen the window is on (or the cursor's) */
static struct wlr_box usable_for(struct xde_toplevel *t) {
	struct xde_server *server = t->server;
	struct wlr_box fb = frame_box(t);
	struct wlr_output *out = wlr_output_layout_output_at(server->output_layout,
		fb.x + fb.width / 2.0, fb.y + fb.height / 2.0);
	if (!out) out = wlr_output_layout_output_at(server->output_layout,
		server->cursor->x, server->cursor->y);
	struct wlr_box ob = {0};
	struct xde_output *xo = output_for(server, out);
	if (xo && xo->usable.width > 0) ob = xo->usable;
	else wlr_output_layout_get_box(server->output_layout, out, &ob);
	return ob;
}

static void place(struct xde_toplevel *t, struct wlr_box b) {
	tl_move(t, b.x, b.y);
	tl_set_size(t, b.width, b.height - frame_th(t));
}

/* Snap layouts: 1 left half, 2 right half, 3 top left, 4 top right,
 * 5 bottom left, 6 bottom right quarter. 7 is only a drag zone (top edge = maximize). */
static struct wlr_box snap_box(struct wlr_box u, int snap) {
	int hw = u.width / 2, hh = u.height / 2;
	switch (snap) {
	case 1: return (struct wlr_box){ u.x, u.y, hw, u.height };
	case 2: return (struct wlr_box){ u.x + hw, u.y, u.width - hw, u.height };
	case 3: return (struct wlr_box){ u.x, u.y, hw, hh };
	case 4: return (struct wlr_box){ u.x + hw, u.y, u.width - hw, hh };
	case 5: return (struct wlr_box){ u.x, u.y + hh, hw, u.height - hh };
	case 6: return (struct wlr_box){ u.x + hw, u.y + hh, u.width - hw, u.height - hh };
	case 10: return (struct wlr_box){ u.x, u.y, u.width, hh };
	case 11: return (struct wlr_box){ u.x, u.y + hh, u.width, u.height - hh };
	}
	return u;
}
static uint32_t snap_edges(int snap) {
	if (snap == 10) return WLR_EDGE_LEFT | WLR_EDGE_RIGHT | WLR_EDGE_TOP;
	if (snap == 11) return WLR_EDGE_LEFT | WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM;
	uint32_t e = 0;
	if (snap == 1 || snap == 3 || snap == 5) e |= WLR_EDGE_LEFT;
	if (snap == 2 || snap == 4 || snap == 6) e |= WLR_EDGE_RIGHT;
	if (snap <= 4) e |= WLR_EDGE_TOP;
	if (snap <= 2 || snap >= 5) e |= WLR_EDGE_BOTTOM;
	return e;
}

static void snap_in(struct xde_toplevel *t, int side, struct wlr_box u) {
	if (!t->maximized && !t->snap) t->saved = frame_box(t);
	if (t->maximized) {
		t->maximized = false;
		tl_set_maximized(t, false);
		if (t->ftl) wlr_foreign_toplevel_handle_v1_set_maximized(t->ftl, false);
	}
	t->snap = side;
	place(t, snap_box(u, side));
	tl_set_tiled(t, snap_edges(side));
	deco_update(t);
}
static void snap_to(struct xde_toplevel *t, int side) { snap_in(t, side, usable_for(t)); }

static void unsnap(struct xde_toplevel *t) {
	t->snap = 0;
	tl_set_tiled(t, WLR_EDGE_NONE);
	place(t, t->saved);
	deco_update(t);
}

static void win_shortcut(struct xde_server *server, xkb_keysym_t sym) {
	struct xde_toplevel *t = server->focused;
	if (!t || !tl_ready(t)) return;
	if (t->fullscreen && sym != XKB_KEY_Down) return; /* games: no snapping */
	/* where each arrow goes from each state
	 * (index: 0 free, 1 L, 2 R, 3 TL, 4 TR, 5 BL, 6 BR; -1 unsnap, 8 maximize, 9 minimize) */
	static const int go_left[7]  = { 1, 1, -1, 3, 3, 5, 5 };
	static const int go_right[7] = { 2, -1, 2, 4, 4, 6, 6 };
	static const int go_up[7]    = { 8, 3, 4, 8, 8, 1, 2 };
	static const int go_down[7]  = { 9, 5, 6, 1, 2, -1, -1 };
	int cur = t->snap >= 0 && t->snap <= 6 ? t->snap : 0;
	int to = sym == XKB_KEY_Left ? go_left[cur] : sym == XKB_KEY_Right ? go_right[cur] :
		sym == XKB_KEY_Up ? go_up[cur] : go_down[cur];
	/* portrait screen: halves are top and bottom (Super+Up / Super+Down) */
	struct wlr_box u = usable_for(t);
	bool portrait = u.height > u.width;
	if (t->snap == 10 || t->snap == 11) {
		bool top = t->snap == 10;
		to = sym == XKB_KEY_Left ? (top ? 3 : 5) : sym == XKB_KEY_Right ? (top ? 4 : 6) :
			sym == XKB_KEY_Up ? (top ? 8 : -1) : (top ? -1 : 9);
	} else if (portrait && !t->maximized && cur == 0 && (sym == XKB_KEY_Up || sym == XKB_KEY_Down))
		to = sym == XKB_KEY_Up ? 10 : 11;
	else if (portrait && (cur == 3 || cur == 4) && sym == XKB_KEY_Down) to = 10;
	else if (portrait && (cur == 5 || cur == 6) && sym == XKB_KEY_Up) to = 11;
	if (t->maximized) {
		if (sym == XKB_KEY_Down) { xde_toggle_maximize(t); return; }
		if (sym == XKB_KEY_Up) return;
	}
	/* already on that side: on to the next screen, on its near side, like KWin */
	if (cur && !t->maximized && (sym == XKB_KEY_Left ? cur % 2 : cur % 2 == 0) &&
			(sym == XKB_KEY_Left || sym == XKB_KEY_Right)) {
		struct wlr_box ob;
		struct wlr_output *here = wlr_output_layout_output_at(server->output_layout, u.x + u.width / 2.0, u.y + u.height / 2.0);
		wlr_output_layout_get_box(server->output_layout, here, &ob);
		struct wlr_output *next = here ? wlr_output_layout_adjacent_output(server->output_layout,
			sym == XKB_KEY_Left ? WLR_DIRECTION_LEFT : WLR_DIRECTION_RIGHT, here,
			ob.x + ob.width / 2.0, ob.y + ob.height / 2.0) : NULL;
		struct xde_output *xo = next ? output_for(server, next) : NULL;
		if (xo && !wlr_box_empty(&xo->usable)) {
			t->user_moved = true;
			t->saved.x += xo->usable.x - u.x; /* its free size and place go along */
			t->saved.y += xo->usable.y - u.y;
			snap_in(t, sym == XKB_KEY_Left ? cur + 1 : cur - 1, xo->usable);
			return;
		}
	}
	if (to == -1) unsnap(t);
	else if (to == 9) xde_minimize(t);
	else if (to == 8) {
		if (t->maximized) return;
		struct wlr_box keep = t->saved;
		bool was_snapped = t->snap != 0;
		if (t->snap) { t->snap = 0; tl_set_tiled(t, WLR_EDGE_NONE); }
		xde_toggle_maximize(t);
		if (was_snapped) t->saved = keep; /* restore goes to the floating size */
	} else snap_to(t, to);
}

/* ---- drag to a screen edge: preview, then snap on release ---- */
#define SNAP_SIDE 20         /* the mouse this close to the left or right, like KWin */
#define SNAP_TOP 5
#define SNAP_CORNER 0.25     /* part of the height that gives a quarter */
#define SNAP_WAIT 250        /* ms, on a border where the next screen begins */

/* The zone under the mouse. *between: another screen starts right there, so the
 * mouse may just be passing by. */
static int snap_zone_at(struct xde_server *server, struct wlr_box *u_out, bool *between) {
	double cx = server->cursor->x, cy = server->cursor->y;
	struct wlr_output_layout *L = server->output_layout;
	struct wlr_output *wo = wlr_output_layout_output_at(L, cx, cy);
	*between = false;
	*u_out = (struct wlr_box){0};
	if (!wo) return 0;
	struct wlr_box ob;
	wlr_output_layout_get_box(L, wo, &ob);
	struct xde_output *xo = output_for(server, wo);
	struct wlr_box u = xo && xo->usable.width > 0 ? xo->usable : ob;
	*u_out = u;
	bool left = cx < u.x + SNAP_SIDE, right = !left && cx >= u.x + u.width - SNAP_SIDE;
	bool ntop = cy < u.y + u.height * SNAP_CORNER, nbot = cy >= u.y + u.height * (1 - SNAP_CORNER);
	bool portrait = ob.height > ob.width;
	if (left || right) {
		*between = wlr_output_layout_output_at(L, left ? ob.x - 1 : ob.x + ob.width, cy) != NULL;
		if (ntop || nbot) return (ntop ? 3 : 5) + right;
		if (portrait) return cy < u.y + u.height / 2.0 ? 10 : 11; /* the sides give the top or bottom half */
		return left ? 1 : 2;
	}
	if (cy < u.y + SNAP_TOP) {
		*between = wlr_output_layout_output_at(L, cx, ob.y - 1) != NULL;
		return 7;
	}
	if (portrait && cy >= u.y + u.height - SNAP_TOP) {
		*between = wlr_output_layout_output_at(L, cx, ob.y + ob.height) != NULL;
		return 11;
	}
	return 0;
}

static void snap_preview(struct xde_server *server, int zone, struct wlr_box u) {
	server->snap_zone = zone;
	if (!zone) {
		if (server->snap_tree) wlr_scene_node_set_enabled(&server->snap_tree->node, false);
		return;
	}
	if (!server->snap_tree) {
		server->snap_tree = wlr_scene_tree_create(server->windows);
		float fill[4] = { 0.24f * 0.28f, 0.56f * 0.28f, 0.91f * 0.28f, 0.28f }; /* premultiplied accent */
		float line[4] = { 0.24f * 0.85f, 0.56f * 0.85f, 0.91f * 0.85f, 0.85f };
		server->snap_rect[0] = wlr_scene_rect_create(server->snap_tree, 1, 1, fill);
		for (int i = 1; i < 5; i++) server->snap_rect[i] = wlr_scene_rect_create(server->snap_tree, 1, 1, line);
	}
	struct wlr_box b = zone == 7 ? u : snap_box(u, zone);
	int g = 6; /* inset, so it reads as a floating card */
	b.x += g; b.y += g; b.width -= 2 * g; b.height -= 2 * g;
	wlr_scene_node_set_position(&server->snap_tree->node, b.x, b.y);
	wlr_scene_rect_set_size(server->snap_rect[0], b.width, b.height);
	wlr_scene_rect_set_size(server->snap_rect[1], b.width, 2);
	wlr_scene_rect_set_size(server->snap_rect[2], b.width, 2);
	wlr_scene_node_set_position(&server->snap_rect[2]->node, 0, b.height - 2);
	wlr_scene_rect_set_size(server->snap_rect[3], 2, b.height);
	wlr_scene_rect_set_size(server->snap_rect[4], 2, b.height);
	wlr_scene_node_set_position(&server->snap_rect[4]->node, b.width - 2, 0);
	wlr_scene_node_set_enabled(&server->snap_tree->node, true);
	/* behind the window being dragged, above the rest */
	if (server->grabbed_toplevel) wlr_scene_node_place_below(&server->snap_tree->node, &server->grabbed_toplevel->scene_tree->node);
}

static int snap_waited(void *data) {
	struct xde_server *server = data;
	if (server->cursor_mode == XDE_CURSOR_MOVE) snap_preview(server, server->snap_want, server->snap_u);
	return 0;
}

/* the window being dragged moved: show, change or drop the preview */
static void snap_track(struct xde_server *server) {
	struct wlr_box u;
	bool between;
	int zone = snap_zone_at(server, &u, &between);
	if (zone == server->snap_want && (!zone || wlr_box_equal(&u, &server->snap_u))) return;
	server->snap_want = zone;
	server->snap_u = u;
	if (!server->snap_timer)
		server->snap_timer = wl_event_loop_add_timer(wl_display_get_event_loop(server->wl_display), snap_waited, server);
	bool wait = zone && between && server->snap_timer;
	if (server->snap_timer) wl_event_source_timer_update(server->snap_timer, wait ? SNAP_WAIT : 0);
	snap_preview(server, wait ? 0 : zone, u);
}

static void snap_end(struct xde_server *server) {
	if (server->snap_timer) wl_event_source_timer_update(server->snap_timer, 0);
	server->snap_want = 0;
	if (server->snap_zone) snap_preview(server, 0, server->snap_u);
}

static void snap_drop(struct xde_server *server) {
	struct xde_toplevel *t = server->grabbed_toplevel;
	int zone = server->snap_zone;
	struct wlr_box u = server->snap_u;
	snap_end(server);
	if (!zone || !t) return;
	if (zone == 7) {
		if (!t->maximized) {
			/* restore must go back to the size before the drag, not the snapped one */
			toggle_maximize(t, &u); /* the screen of the mouse, where the preview was */
		}
	} else snap_in(t, zone, u);
}

/* Super+D: hide every window, press again to bring them back */
static void show_desktop(struct xde_server *server) {
	struct xde_toplevel *t;
	bool any = false;
	wl_list_for_each(t, &server->toplevels, link) if (!t->minimized && t->ws == server->ws) { any = true; break; }
	/* focusing and minimizing reorder the list: work on a snapshot, oldest first */
	struct xde_toplevel *v[64];
	int n = 0;
	wl_list_for_each_reverse(t, &server->toplevels, link) if (n < 64 && t->ws == server->ws) v[n++] = t;
	for (int i = 0; i < n; i++) {
		t = v[i];
		if (any && !t->minimized) { t->desk_hidden = true; xde_minimize(t); }
		else if (!any && t->desk_hidden) {
			t->desk_hidden = false;
			t->minimized = false;
			if (t->ftl) wlr_foreign_toplevel_handle_v1_set_minimized(t->ftl, false);
			ws_show(t);
			focus_toplevel(t);
		}
	}
}

/* ---- Alt+Tab ---- */
static void switcher_redraw(struct xde_server *server) {
	struct wlr_output *out = wlr_output_layout_output_at(server->output_layout,
		server->cursor->x, server->cursor->y);
	struct wlr_box ob = {0};
	if (out) wlr_output_layout_get_box(server->output_layout, out, &ob);
	switcher_draw(server, &ob);
}

static void switcher_start(struct xde_server *server, bool back) {
	server->sw_n = 0;
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) /* list is most recent first */
		if (server->sw_n < 16 && t->ws == server->ws) server->sw_list[server->sw_n++] = t;
	if (!server->sw_n) return;
	server->switching = true;
	server->sw_sel = server->sw_n == 1 ? 0 : back ? server->sw_n - 1 : 1;
	switcher_redraw(server);
}

static void switcher_step(struct xde_server *server, int d) {
	server->sw_sel = (server->sw_sel + d + server->sw_n) % server->sw_n;
	switcher_redraw(server);
}

static void switcher_end(struct xde_server *server, bool commit) {
	server->switching = false;
	switcher_hide(server);
	if (!commit || server->sw_sel >= server->sw_n) return;
	struct xde_toplevel *t = server->sw_list[server->sw_sel];
	if (t->minimized) {
		t->minimized = false;
		t->desk_hidden = false;
		if (t->ftl) wlr_foreign_toplevel_handle_v1_set_minimized(t->ftl, false);
		ws_show(t);
	}
	focus_toplevel(t);
}

/* a toplevel went away: drop it from the open switcher */
void switcher_forget(struct xde_server *server, struct xde_toplevel *gone) {
	if (!server->switching) return;
	int k = 0;
	for (int i = 0; i < server->sw_n; i++) if (server->sw_list[i] != gone) server->sw_list[k++] = server->sw_list[i];
	server->sw_n = k;
	if (!k) { switcher_end(server, false); return; }
	if (server->sw_sel >= k) server->sw_sel = k - 1;
	switcher_redraw(server);
}

/* volume, music and brightness keys: they also work on the lock screen */
static bool media_key(struct xde_server *server, xkb_keysym_t k) {
	const char *cmd = NULL;
	switch (k) {
	case XKB_KEY_XF86AudioRaiseVolume: cmd = "vol up\n"; break;
	case XKB_KEY_XF86AudioLowerVolume: cmd = "vol down\n"; break;
	case XKB_KEY_XF86AudioMute: cmd = "mute\n"; break;
	case XKB_KEY_XF86AudioMicMute: cmd = "micmute\n"; break;
	case XKB_KEY_XF86AudioPlay: case XKB_KEY_XF86AudioPause: cmd = "media PlayPause\n"; break;
	case XKB_KEY_XF86AudioNext: cmd = "media Next\n"; break;
	case XKB_KEY_XF86AudioPrev: cmd = "media Previous\n"; break;
	case XKB_KEY_XF86AudioStop: cmd = "media Stop\n"; break;
	case XKB_KEY_XF86MonBrightnessUp: color_brightness(server, 1); return true;
	case XKB_KEY_XF86MonBrightnessDown: color_brightness(server, -1); return true;
	default: return false;
	}
	bar_send(cmd);
	return true;
}

static bool is_super(xkb_keysym_t s) { return s == XKB_KEY_Super_L || s == XKB_KEY_Super_R; }

static void keyboard_handle_key(
		struct wl_listener *listener, void *data) {
	/* This event is raised when a key is pressed or released. */
	struct xde_keyboard *keyboard =
		wl_container_of(listener, keyboard, key);
	struct xde_server *server = keyboard->server;
	struct wlr_keyboard_key_event *event = data;
	struct wlr_seat *seat = server->seat;

	/* Translate libinput keycode -> xkbcommon */
	uint32_t keycode = event->keycode + 8;
	const xkb_keysym_t *syms;
	int nsyms = xkb_state_key_get_syms(
			keyboard->wlr_keyboard->xkb_state, keycode, &syms);
	bool pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;
	uint32_t mods = wlr_keyboard_get_modifiers(keyboard->wlr_keyboard);

	bool handled = false;
	if (pressed && xde_activity(server)) return; /* this key only woke the screens */
	if (server->locked) {
		server->super_tap = false;
		for (int i = 0; i < nsyms && pressed; i++) if (media_key(server, syms[i])) return;
		goto pass; /* keyboard focus is only ever a lock surface now */
	}
	if (server->drag && pressed) {
		for (int i = 0; i < nsyms; i++) if (syms[i] == XKB_KEY_Escape) { xde_drag_cancel(server); return; }
	}
	/* Super alone (pressed and released with nothing in between) opens Start */
	for (int i = 0; i < nsyms; i++) {
		if (!is_super(syms[i])) continue;
		if (pressed) server->super_tap = true;
		else if (server->super_tap) { server->super_tap = false; bar_send("start\n"); }
		goto pass; /* the client still sees the modifier itself */
	}
	if (pressed) server->super_tap = false;

	/* while the switcher is open it owns the keyboard */
	if (server->switching) {
		if (pressed)
			for (int i = 0; i < nsyms; i++) {
				if (syms[i] == XKB_KEY_Tab || syms[i] == XKB_KEY_ISO_Left_Tab)
					switcher_step(server, (mods & WLR_MODIFIER_SHIFT) || syms[i] == XKB_KEY_ISO_Left_Tab ? -1 : 1);
				else if (syms[i] == XKB_KEY_Right) switcher_step(server, 1);
				else if (syms[i] == XKB_KEY_Left) switcher_step(server, -1);
				else if (syms[i] == XKB_KEY_Escape) switcher_end(server, false);
				else if (syms[i] == XKB_KEY_Return) switcher_end(server, true);
			}
		return;
	}

	if (pressed) {
		/* custom shortcuts first (Settings > Keyboard), then the built in ones */
		uint32_t m4 = mods & (WLR_MODIFIER_LOGO | WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_SHIFT);
		xkb_keysym_t raw = xkb_state_key_get_one_sym(keyboard->wlr_keyboard->xkb_state, keycode);
		xkb_layout_index_t lay = xkb_state_key_get_layout(keyboard->wlr_keyboard->xkb_state, keycode);
		const xkb_keysym_t *base;
		/* level 0 sym: Shift+S must match "Shift+S", not "Shift+s" vs "S" games */
		int nb = xkb_keymap_key_get_syms_by_level(keyboard->wlr_keyboard->keymap, keycode, lay, 0, &base);
		xkb_keysym_t ks = xkb_keysym_to_lower(nb > 0 ? base[0] : raw);
		for (int b = 0; b < server->nbinds && !handled; b++)
			if (server->binds[b].mods == m4 && server->binds[b].sym == ks) { spawn(server->binds[b].cmd); handled = true; }
		/* Print and Super+Shift+S: Flameshot on the screen of the mouse; Shift+Print
		 * (or Ctrl+Print): every screen at once */
		if (!handled && (ks == XKB_KEY_Print || ks == XKB_KEY_Sys_Req)) {
			if (m4 & (WLR_MODIFIER_SHIFT | WLR_MODIFIER_CTRL)) spawn("${XDE_SHOT:-xde-shot} -f");
			else spawn_shot(server);
			handled = true;
		} else if (!handled && m4 == (WLR_MODIFIER_LOGO | WLR_MODIFIER_SHIFT) && ks == XKB_KEY_s) {
			spawn_shot(server);
			handled = true;
		}
		for (int i = 0; i < nsyms && !handled; i++) {
			xkb_keysym_t k = syms[i];
			if (media_key(server, k)) { handled = true; continue; }
			if ((mods & WLR_MODIFIER_ALT) && (k == XKB_KEY_Tab || k == XKB_KEY_ISO_Left_Tab)) {
				switcher_start(server, (mods & WLR_MODIFIER_SHIFT) || k == XKB_KEY_ISO_Left_Tab);
				handled = true;
			} else if ((mods & WLR_MODIFIER_ALT) && k == XKB_KEY_F4) {
				if (server->focused) tl_send_close(server->focused);
				handled = true;
			} else if ((mods & WLR_MODIFIER_LOGO) && (mods & WLR_MODIFIER_CTRL) &&
					(ks == XKB_KEY_Left || ks == XKB_KEY_Right || (ks >= XKB_KEY_1 && ks <= XKB_KEY_9))) {
				/* virtual desktops: arrows step, a number jumps, Shift takes the window along */
				bool carry = mods & WLR_MODIFIER_SHIFT;
				if (ks == XKB_KEY_Left || ks == XKB_KEY_Right) ws_step(server, ks == XKB_KEY_Left ? -1 : 1, carry);
				else {
					struct xde_toplevel *ct = carry ? server->focused : NULL;
					int n = (int)(ks - XKB_KEY_1);
					if (n < server->nws && ct) ws_move(ct, n);
					ws_switch(server, n);
					if (ct) focus_toplevel(ct);
				}
				handled = true;
			} else if (mods & WLR_MODIFIER_LOGO) {
				handled = true;
				if (k == XKB_KEY_e || k == XKB_KEY_E) {
					/* the shell knows the default file manager */
					if (server->bar_exit) bar_send("files\n");
					else spawn("${XDE_FILES:-xplora}");
				} else if (k == XKB_KEY_d || k == XKB_KEY_D) show_desktop(server);
				else if (k == XKB_KEY_l || k == XKB_KEY_L) xde_lock_now(server);
				else if (k == XKB_KEY_Left || k == XKB_KEY_Right || k == XKB_KEY_Up || k == XKB_KEY_Down)
					win_shortcut(server, k);
				else if (k == XKB_KEY_a || k == XKB_KEY_A) bar_send("qs\n");
				else if (k == XKB_KEY_v || k == XKB_KEY_V) bar_send("clip\n");
				else handled = false;
			}
		}
	}
	if (handled) return;
pass:
	wlr_seat_set_keyboard(seat, keyboard->wlr_keyboard);
	wlr_seat_keyboard_notify_key(seat, event->time_msec,
		event->keycode, event->state);
}

static void keyboard_handle_destroy(struct wl_listener *listener, void *data) {
	/* This event is raised by the keyboard base wlr_input_device to signal
	 * the destruction of the wlr_keyboard. It will no longer receive events
	 * and should be destroyed.
	 */
	struct xde_keyboard *keyboard =
		wl_container_of(listener, keyboard, destroy);
	/* the keyboard holding Alt went away (unplugged, virtual one closed): take the pick */
	if (keyboard->server->switching) switcher_end(keyboard->server, true);
	wl_list_remove(&keyboard->modifiers.link);
	wl_list_remove(&keyboard->key.link);
	wl_list_remove(&keyboard->destroy.link);
	wl_list_remove(&keyboard->link);
	free(keyboard);
}

/* xde.conf repeat/layout -> one keyboard. Unset values follow KDE's
 * kcminputrc so a KDE user keeps the same feel. */
static void kb_apply(struct xde_server *server, struct xde_keyboard *kb) {
	if (!kb->virt) {
		struct xkb_rule_names names = { 0 };
		if (server->kb_layout[0]) names.layout = server->kb_layout;
		if (server->kb_variant[0]) names.variant = server->kb_variant;
		struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
		struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
		if (!keymap) keymap = xkb_keymap_new_from_names(context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
		if (keymap) wlr_keyboard_set_keymap(kb->wlr_keyboard, keymap);
		xkb_keymap_unref(keymap);
		xkb_context_unref(context);
	}
	wlr_keyboard_set_repeat_info(kb->wlr_keyboard, server->repeat_rate, server->repeat_delay);
}

/* value of key in [section] of KDE's kcminputrc, or NULL */
static const char *kde_ini(const char *section, const char *key, char *out, size_t n) {
	const char *home = getenv("HOME"), *xc = getenv("XDG_CONFIG_HOME");
	char p[600], line[256];
	if (xc && *xc) snprintf(p, sizeof(p), "%s/kcminputrc", xc);
	else snprintf(p, sizeof(p), "%s/.config/kcminputrc", home ? home : "");
	FILE *f = fopen(p, "r");
	if (!f) return NULL;
	bool in = false, found = false;
	size_t kl = strlen(key), sl = strlen(section);
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '[') { in = !strncmp(line, section, sl) && line[sl] == '\n'; continue; }
		if (in && !strncmp(line, key, kl) && line[kl] == '=') {
			snprintf(out, n, "%s", line + kl + 1);
			out[strcspn(out, "\r\n")] = 0;
			found = true;
			break;
		}
	}
	fclose(f);
	return found ? out : NULL;
}
static int kde_input(const char *key, int def) {
	char v[64];
	return kde_ini("[Keyboard]", key, v, sizeof(v)) ? atoi(v) : def;
}

/* ---- mouse and touchpad (Settings > Mouse): xde.conf first, then KDE's values ---- */
static double conf_num(struct xde_server *server, const char *key, const char *kde_key, double def) {
	char v[64];
	themefile_conf_get(server->config_path, key, v, sizeof(v), "");
	if (v[0]) return atof(v);
	if (kde_key && kde_ini("[Libinput][Defaults][Pointer]", kde_key, v, sizeof(v))) {
		if (!strcmp(v, "true")) return 1;
		if (!strcmp(v, "false")) return 0;
		return atof(v);
	}
	return def;
}
static void mouse_load(struct xde_server *server) {
	struct xde_mouse *m = &server->mouse;
	/* KDE keeps speed as -1..1 and the profile as libinput's bit (1 flat, 2 adaptive) */
	double kspeed = conf_num(server, "", "PointerAcceleration", 0);
	m->speed = conf_num(server, "mouse_speed", NULL, kspeed * 100) / 100.0;
	char v[32];
	themefile_conf_get(server->config_path, "mouse_accel", v, sizeof(v), "");
	if (v[0]) m->flat = !strcmp(v, "flat");
	else m->flat = conf_num(server, "", "PointerAccelerationProfile", 2) == 1;
	m->left_handed = conf_num(server, "mouse_left_handed", "LeftHanded", 0) != 0;
	m->natural = conf_num(server, "mouse_natural", "NaturalScroll", 0) != 0;
	m->scroll = conf_num(server, "scroll_speed", NULL, conf_num(server, "", "ScrollFactor", 1) * 100) / 100.0;
	m->tp_tap = conf_num(server, "tp_tap", NULL, 1) != 0;
	m->tp_natural = conf_num(server, "tp_natural", NULL, 1) != 0;
	m->tp_dwt = conf_num(server, "tp_dwt", NULL, 1) != 0;
	if (m->speed < -1) m->speed = -1;
	if (m->speed > 1) m->speed = 1;
	if (m->scroll < 0.1 || m->scroll > 10) m->scroll = 1;
	/* cursor theme and size: xde.conf, else KDE [Mouse], else default 24 */
	char theme[64] = "", size[16] = "";
	themefile_conf_get(server->config_path, "cursor_theme", theme, sizeof(theme), "");
	themefile_conf_get(server->config_path, "cursor_size", size, sizeof(size), "");
	if (!theme[0]) kde_ini("[Mouse]", "cursorTheme", theme, sizeof(theme));
	if (!size[0]) kde_ini("[Mouse]", "cursorSize", size, sizeof(size));
	int sz = atoi(size);
	if (sz < 16 || sz > 128) sz = 24;
	if (sz != m->cursor_size || strcmp(theme, m->cursor_theme)) {
		m->cursor_size = sz;
		snprintf(m->cursor_theme, sizeof(m->cursor_theme), "%s", theme);
		/* apps started from now on use the same cursor */
		char n[16];
		snprintf(n, sizeof(n), "%d", sz);
		setenv("XCURSOR_SIZE", n, 1);
		if (theme[0]) setenv("XCURSOR_THEME", theme, 1);
		if (server->cursor_mgr) {
			struct wlr_xcursor_manager *old = server->cursor_mgr;
			server->cursor_mgr = wlr_xcursor_manager_create(theme[0] ? theme : NULL, sz);
			xde_cursor(server, "default");
			wlr_xcursor_manager_destroy(old);
			xwl_cursor(server);
		}
	}
}
static void pointer_apply(struct xde_server *server, struct wlr_input_device *dev) {
	if (!wlr_input_device_is_libinput(dev)) return;
	struct libinput_device *li = wlr_libinput_get_device_handle(dev);
	struct xde_mouse *m = &server->mouse;
	bool touchpad = libinput_device_config_tap_get_finger_count(li) > 0;
	if (libinput_device_config_accel_is_available(li)) {
		libinput_device_config_accel_set_speed(li, m->speed);
		if (!touchpad)
			libinput_device_config_accel_set_profile(li, m->flat ?
				LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT : LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE);
	}
	if (libinput_device_config_left_handed_is_available(li))
		libinput_device_config_left_handed_set(li, m->left_handed);
	if (libinput_device_config_scroll_has_natural_scroll(li))
		libinput_device_config_scroll_set_natural_scroll_enabled(li, touchpad ? m->tp_natural : m->natural);
	if (touchpad) {
		libinput_device_config_tap_set_enabled(li, m->tp_tap ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
		if (libinput_device_config_dwt_is_available(li))
			libinput_device_config_dwt_set_enabled(li, m->tp_dwt ? LIBINPUT_CONFIG_DWT_ENABLED : LIBINPUT_CONFIG_DWT_DISABLED);
	}
}
static void pointer_destroy(struct wl_listener *l, void *data) {
	struct xde_pointer *p = wl_container_of(l, p, destroy);
	wl_list_remove(&p->destroy.link);
	wl_list_remove(&p->link);
	free(p);
}

/* "Super+Shift+S" -> mods + lowercase keysym; false if unknown */
static bool parse_combo(const char *s, uint32_t *mods, uint32_t *sym) {
	char buf[128];
	snprintf(buf, sizeof(buf), "%s", s);
	*mods = 0; *sym = 0;
	char *save = NULL;
	for (char *t = strtok_r(buf, "+", &save); t; t = strtok_r(NULL, "+", &save)) {
		if (!strcasecmp(t, "Super") || !strcasecmp(t, "Meta") || !strcasecmp(t, "Win") || !strcasecmp(t, "Logo")) *mods |= WLR_MODIFIER_LOGO;
		else if (!strcasecmp(t, "Ctrl") || !strcasecmp(t, "Control")) *mods |= WLR_MODIFIER_CTRL;
		else if (!strcasecmp(t, "Alt")) *mods |= WLR_MODIFIER_ALT;
		else if (!strcasecmp(t, "Shift")) *mods |= WLR_MODIFIER_SHIFT;
		else {
			xkb_keysym_t k = xkb_keysym_from_name(t, XKB_KEYSYM_CASE_INSENSITIVE);
			if (k == XKB_KEY_NoSymbol) return false;
			*sym = xkb_keysym_to_lower(k);
		}
	}
	return *sym != 0;
}

void xde_input_load(struct xde_server *server) {
	const char *c = server->config_path;
	char v[320];
	themefile_conf_get(c, "repeat_rate", v, sizeof(v), "");
	server->repeat_rate = v[0] ? atoi(v) : kde_input("RepeatRate", 25);
	themefile_conf_get(c, "repeat_delay", v, sizeof(v), "");
	server->repeat_delay = v[0] ? atoi(v) : kde_input("RepeatDelay", 600);
	if (server->repeat_rate < 0 || server->repeat_rate > 100) server->repeat_rate = 25;
	if (server->repeat_delay < 100 || server->repeat_delay > 3000) server->repeat_delay = 600;
	char lay[64], var[64];
	themefile_conf_get(c, "kb_layout", lay, sizeof(lay), "");
	themefile_conf_get(c, "kb_variant", var, sizeof(var), "");
	bool keymap_changed = strcmp(lay, server->kb_layout) || strcmp(var, server->kb_variant);
	snprintf(server->kb_layout, sizeof(server->kb_layout), "%s", lay);
	snprintf(server->kb_variant, sizeof(server->kb_variant), "%s", var);
	server->nbinds = 0;
	for (int i = 1; i <= 16; i++) {
		char key[24];
		snprintf(key, sizeof(key), "shortcut%d", i);
		themefile_conf_get(c, key, v, sizeof(v), "");
		char *sp = strchr(v, ' ');
		if (!sp) continue;
		*sp = 0;
		char *cmd = sp + 1;
		while (*cmd == ' ') cmd++;
		struct xde_bind *b = &server->binds[server->nbinds];
		if (!*cmd || !parse_combo(v, &b->mods, &b->sym)) continue;
		snprintf(b->cmd, sizeof(b->cmd), "%s", cmd);
		server->nbinds++;
	}
	mouse_load(server);
	wlr_log(WLR_INFO, "input: mouse speed %.2f %s left_handed %d natural %d scroll %.2f, cursor %s %d",
		server->mouse.speed, server->mouse.flat ? "flat" : "adaptive", server->mouse.left_handed,
		server->mouse.natural, server->mouse.scroll, server->mouse.cursor_theme, server->mouse.cursor_size);
	if (!server->seat) return; /* first call happens before the seat exists */
	struct xde_pointer *ptr;
	wl_list_for_each(ptr, &server->pointers, link) pointer_apply(server, ptr->dev);
	struct xde_keyboard *kb;
	wl_list_for_each(kb, &server->keyboards, link) {
		if (keymap_changed) kb_apply(server, kb);
		else wlr_keyboard_set_repeat_info(kb->wlr_keyboard, server->repeat_rate, server->repeat_delay);
	}
}

static void server_new_keyboard(struct xde_server *server,
		struct wlr_input_device *device, bool own_keymap) {
	struct wlr_keyboard *wlr_keyboard = wlr_keyboard_from_input_device(device);

	struct xde_keyboard *keyboard = calloc(1, sizeof(*keyboard));
	keyboard->server = server;
	keyboard->wlr_keyboard = wlr_keyboard;

	keyboard->virt = own_keymap;
	kb_apply(server, keyboard);

	/* Here we set up listeners for keyboard events. */
	keyboard->modifiers.notify = keyboard_handle_modifiers;
	wl_signal_add(&wlr_keyboard->events.modifiers, &keyboard->modifiers);
	keyboard->key.notify = keyboard_handle_key;
	wl_signal_add(&wlr_keyboard->events.key, &keyboard->key);
	keyboard->destroy.notify = keyboard_handle_destroy;
	wl_signal_add(&device->events.destroy, &keyboard->destroy);

	wlr_seat_set_keyboard(server->seat, keyboard->wlr_keyboard);

	/* And add the keyboard to our list of keyboards */
	wl_list_insert(&server->keyboards, &keyboard->link);
}

static void server_new_pointer(struct xde_server *server,
		struct wlr_input_device *device) {
	/* We don't do anything special with pointers. All of our pointer handling
	 * is proxied through wlr_cursor. On another compositor, you might take this
	 * opportunity to do libinput configuration on the device to set
	 * acceleration, etc. */
	wlr_cursor_attach_input_device(server->cursor, device);
	struct xde_pointer *p = calloc(1, sizeof(*p));
	if (!p) return;
	p->dev = device;
	p->destroy.notify = pointer_destroy;
	wl_signal_add(&device->events.destroy, &p->destroy);
	wl_list_insert(&server->pointers, &p->link);
	pointer_apply(server, device);
}

static void server_new_vkbd(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(listener, server, new_vkbd);
	struct wlr_virtual_keyboard_v1 *vk = data;
	server_new_keyboard(server, &vk->keyboard.base, true);
	/* The focused client must learn the new keymap. */
	if (server->layer_kb) xde_kb_enter(server, server->layer_kb);
	else if (server->focused) xde_kb_enter(server, tl_surface(server->focused));
}

static void server_new_input(struct wl_listener *listener, void *data) {
	/* This event is raised by the backend when a new input device becomes
	 * available. */
	struct xde_server *server =
		wl_container_of(listener, server, new_input);
	struct wlr_input_device *device = data;
	switch (device->type) {
	case WLR_INPUT_DEVICE_KEYBOARD:
		server_new_keyboard(server, device, false);
		break;
	case WLR_INPUT_DEVICE_POINTER:
		server_new_pointer(server, device);
		break;
	default:
		break;
	}
	/* We need to let the wlr_seat know what our capabilities are, which is
	 * communiciated to the client. In TinyWL we always have a cursor, even if
	 * there are no pointer devices, so we always include that capability. */
	/* Always both: virtual keyboards and hotplug come and go, and clients
	 * that lose wl_keyboard rarely rebind it. */
	wlr_seat_set_capabilities(server->seat,
		WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
}

static void seat_request_cursor(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(
			listener, server, request_cursor);
	/* This event is raised by the seat when a client provides a cursor image */
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	struct wlr_seat_client *focused_client =
		server->seat->pointer_state.focused_client;
	/* This can be sent by any client, so we check to make sure this one is
	 * actually has pointer focus first. */
	if (focused_client == event->seat_client) {
		/* Once we've vetted the client, we can tell the cursor to use the
		 * provided surface as the cursor image. It will set the hardware cursor
		 * on the output that it's currently on and continue to do so as the
		 * cursor moves between outputs. */
		server->cursor_name = "client";
		wlr_cursor_set_surface(server->cursor, event->surface,
				event->hotspot_x, event->hotspot_y);
	}
}

static void seat_pointer_focus_change(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(
			listener, server, pointer_focus_change);
	/* The pointer went to another program (or to none): start from the plain arrow.
	 * Programs that never pick a cursor would else keep what was there before, like
	 * the resize arrows of the window border the mouse just crossed. */
	struct wlr_seat_pointer_focus_change_event *event = data;
	if (!event->new_surface || !event->old_surface ||
			wl_resource_get_client(event->new_surface->resource) != wl_resource_get_client(event->old_surface->resource)) {
		xde_cursor(server, "default");
	}
	xde_constraint_check(server);
}

static void seat_request_set_selection(struct wl_listener *listener, void *data) {
	/* This event is raised by the seat when a client wants to set the selection,
	 * usually when the user copies something. wlroots allows compositors to
	 * ignore such requests if they so choose, but in xde we always honor
	 */
	struct xde_server *server = wl_container_of(
			listener, server, request_set_selection);
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(server->seat, event->source, event->serial);
}

/* text marked with the mouse, pasted with the middle button */
static void seat_request_set_primary(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(listener, server, request_set_primary);
	struct wlr_seat_request_set_primary_selection_event *event = data;
	wlr_seat_set_primary_selection(server->seat, event->source, event->serial);
}

/* cursor by name: we draw it, so it is sharp at any scale */
static void request_shape(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(listener, server, request_shape);
	struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
	if (event->device_type == WLR_CURSOR_SHAPE_MANAGER_V1_DEVICE_TYPE_POINTER &&
			event->seat_client == server->seat->pointer_state.focused_client)
		xde_cursor(server, wlr_cursor_shape_v1_name(event->shape));
}

static int frame_th(struct xde_toplevel *t) {
	return xde_has_title(t) ? XDE_TITLE_H : 0;
}

/* Visible frame box in layout coords (title bar included). */
static struct wlr_box frame_box(struct xde_toplevel *t) {
	struct wlr_box *g = tl_geo(t);
	return (struct wlr_box){ t->scene_tree->node.x, t->scene_tree->node.y,
		g->width, g->height + frame_th(t) };
}

/* Topmost toplevel at a point. *surface is NULL when the point is on our
 * own decoration (title bar or border) rather than on a client surface. */
static struct xde_toplevel *desktop_toplevel_at(
		struct xde_server *server, double lx, double ly,
		struct wlr_surface **surface, double *sx, double *sy) {
	*surface = NULL;
	struct wlr_scene_node *node = NULL, *top;
	if (!server->drag) node = wlr_scene_node_at(&server->scene->tree.node, lx, ly, sx, sy);
	else wl_list_for_each_reverse(top, &server->scene->tree.children, link) {
		/* the drag icon sits under the mouse all the time: look through it */
		if (top != &server->drag_tree->node && (node = wlr_scene_node_at(top, lx, ly, sx, sy))) break;
	}
	if (node == NULL) {
		return NULL;
	}
	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_surface *ss =
			wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
		if (ss) {
			*surface = ss->surface;
		}
	}
	struct wlr_scene_tree *tree = node->parent;
	while (tree != NULL && tree->node.data == NULL) {
		tree = tree->node.parent;
	}
	return tree ? tree->node.data : NULL;
}

/* Resize edges when the pointer is in the invisible band just outside an
 * SSD window. */
static uint32_t edge_at(struct xde_server *server, double x, double y,
		struct xde_toplevel **out) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		if (t->minimized || t->ws != server->ws) continue;
		struct wlr_box b = frame_box(t);
		bool inside = x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height;
		if (inside) return 0; /* a window above covers the point */
		if (t->maximized || t->fullscreen) continue;
		if (x < b.x - XDE_EDGE || x >= b.x + b.width + XDE_EDGE ||
				y < b.y - XDE_EDGE || y >= b.y + b.height + XDE_EDGE) continue;
		uint32_t e = 0;
		if (x < b.x) e |= WLR_EDGE_LEFT;
		if (x >= b.x + b.width) e |= WLR_EDGE_RIGHT;
		if (y < b.y) e |= WLR_EDGE_TOP;
		if (y >= b.y + b.height) e |= WLR_EDGE_BOTTOM;
		/* corners are 16 px long along each edge, easy to hit */
		if (!(e & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT))) {
			if (x < b.x + 16) e |= WLR_EDGE_LEFT;
			else if (x >= b.x + b.width - 16) e |= WLR_EDGE_RIGHT;
		} else if (!(e & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM))) {
			if (y < b.y + 16) e |= WLR_EDGE_TOP;
			else if (y >= b.y + b.height - 16) e |= WLR_EDGE_BOTTOM;
		}
		*out = t;
		return e;
	}
	return 0;
}

/* KDE Breeze style: 4 px inside our own frame also grab (sides and bottom only,
 * the title bar top keeps its own 3 px) */
#define XDE_EDGE_IN 4
static uint32_t inner_edges(struct xde_toplevel *t, double x, double y) {
	if (!t->ssd || t->maximized || t->fullscreen || t->minimized) return 0;
	struct wlr_box b = frame_box(t);
	uint32_t e = 0;
	if (x < b.x + XDE_EDGE_IN) e |= WLR_EDGE_LEFT;
	else if (x >= b.x + b.width - XDE_EDGE_IN) e |= WLR_EDGE_RIGHT;
	if (y < b.y + 3) e |= WLR_EDGE_TOP;
	else if (y >= b.y + b.height - XDE_EDGE_IN) e |= WLR_EDGE_BOTTOM;
	/* corners grab a bit more along the edge so they are easy to hit */
	if ((e & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT)) && !(e & (WLR_EDGE_TOP | WLR_EDGE_BOTTOM))) {
		if (y >= b.y + b.height - 16) e |= WLR_EDGE_BOTTOM;
		else if (y < b.y + 8) e |= WLR_EDGE_TOP;
	} else if ((e & WLR_EDGE_BOTTOM) && !(e & (WLR_EDGE_LEFT | WLR_EDGE_RIGHT))) {
		if (x < b.x + 16) e |= WLR_EDGE_LEFT;
		else if (x >= b.x + b.width - 16) e |= WLR_EDGE_RIGHT;
	}
	/* the close button sits in the top right corner: leave it alone */
	if ((e & WLR_EDGE_TOP) && x >= b.x + b.width - 3 * XDE_BTN_W && !(e & WLR_EDGE_RIGHT)) return 0;
	return e;
}

/* layer surface of the desktop (background/bottom): window edges win over it */
static bool low_layer(struct wlr_surface *surface) {
	if (!surface) return true;
	struct wlr_layer_surface_v1 *ls = wlr_layer_surface_v1_try_from_wlr_surface(wlr_surface_get_root_surface(surface));
	return ls && ls->current.layer <= ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
}

static const char *edge_cursor(uint32_t e) {
	switch (e) {
	case WLR_EDGE_TOP: return "n-resize";
	case WLR_EDGE_BOTTOM: return "s-resize";
	case WLR_EDGE_LEFT: return "w-resize";
	case WLR_EDGE_RIGHT: return "e-resize";
	case WLR_EDGE_TOP | WLR_EDGE_LEFT: return "nw-resize";
	case WLR_EDGE_TOP | WLR_EDGE_RIGHT: return "ne-resize";
	case WLR_EDGE_BOTTOM | WLR_EDGE_LEFT: return "sw-resize";
	case WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT: return "se-resize";
	}
	return "default";
}

static void set_hover(struct xde_server *server, struct xde_toplevel *t, int btn) {
	if (server->hover && server->hover != t) {
		server->hover->hover_btn = XDE_BTN_NONE;
		deco_update(server->hover);
	}
	server->hover = t;
	if (t && t->hover_btn != btn) {
		t->hover_btn = btn;
		deco_update(t);
	}
}

static void begin_interactive(struct xde_toplevel *toplevel, enum xde_cursor_mode mode, uint32_t edges);
void xde_begin_resize(struct xde_toplevel *t, uint32_t edges) { begin_interactive(t, XDE_CURSOR_RESIZE, edges); }
void xde_focus(struct xde_toplevel *t) { focus_toplevel(t); }
void xde_focus_next(struct xde_server *server) {
	server->focused = NULL;
	focus_next(server);
}
/* empty desktop: no active window, the wallpaper gets the keyboard */
void xde_focus_none(struct xde_server *server) {
	struct xde_toplevel *prev = server->focused;
	if (prev) {
		tl_set_activated(prev, false);
		if (prev->ftl) wlr_foreign_toplevel_handle_v1_set_activated(prev->ftl, false);
		server->focused = NULL;
		deco_update(prev);
	}
	if (!server->layer_kb && !server->locked) xde_kb_enter(server, server->desktop_kb);
}
void xde_spawn(const char *cmd) { spawn(cmd); }
void xde_bar_send(const char *cmd) { bar_send(cmd); }
void xde_cursor(struct xde_server *server, const char *name) {
	server->cursor_name = name;
	wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, name);
}
static void begin_interactive(struct xde_toplevel *toplevel,
		enum xde_cursor_mode mode, uint32_t edges);

static void reset_cursor_mode(struct xde_server *server) {
	/* Reset the cursor mode to passthrough. */
	snap_end(server);
	server->cursor_mode = XDE_CURSOR_PASSTHROUGH;
	server->grabbed_toplevel = NULL;
}

/* ---- magnet: window edges stick to the screen and to other windows ---- */
#define MAGNET 10            /* px, the distance KWin uses */

struct span { int a, b; };   /* where a box starts and ends in one direction */
static struct span span_of(struct wlr_box b, bool vert) {
	return vert ? (struct span){ b.y, b.y + b.height } : (struct span){ b.x, b.x + b.width };
}
static void pull(int *best, int d) { if (abs(d) < abs(*best)) *best = d; }

/* How far box b of window t has to go, left/right or up/down (vert), for an edge
 * to touch something near. lo, hi: which of its two edges may stick. */
static int magnet(struct xde_toplevel *t, struct wlr_box b, bool vert, bool lo, bool hi) {
	struct xde_server *server = t->server;
	struct span me = span_of(b, vert), side = span_of(b, !vert);
	int best = MAGNET + 1;
	struct xde_output *xo;
	wl_list_for_each(xo, &server->outputs, link) {
		if (wlr_box_empty(&xo->usable)) continue;
		struct span u = span_of(xo->usable, vert), us = span_of(xo->usable, !vert);
		if (side.a >= us.b || side.b <= us.a) continue; /* not on that screen */
		if (lo) pull(&best, u.a - me.a);
		if (hi) pull(&best, u.b - me.b);
	}
	struct xde_toplevel *w;
	wl_list_for_each(w, &server->toplevels, link) {
		if (w == t || w->minimized || w->fullscreen || w->ws != server->ws) continue;
		struct wlr_box fb = frame_box(w);
		struct span o = span_of(fb, vert), os = span_of(fb, !vert);
		if (side.a > os.b + MAGNET || side.b < os.a - MAGNET) continue; /* passes far from it */
		if (lo) pull(&best, o.b - me.a);
		if (hi) pull(&best, o.a - me.b);
		if (abs(side.a - os.b) <= MAGNET || abs(side.b - os.a) <= MAGNET) { /* next to it: line up */
			if (lo) pull(&best, o.a - me.a);
			if (hi) pull(&best, o.b - me.b);
		}
	}
	return abs(best) <= MAGNET ? best : 0;
}

static void process_cursor_move(struct xde_server *server) {
	struct xde_toplevel *toplevel = server->grabbed_toplevel;
	if (toplevel->maximized) {
		/* a maximized window only restores once it is really
		 * dragged, so a plain click or double click on the title stays put. */
		double dx = server->cursor->x - server->press_x, dy = server->cursor->y - server->press_y;
		if (dx * dx + dy * dy < 25) return;
		struct wlr_box fb = frame_box(toplevel);
		double rel = fb.width ? (server->press_x - fb.x) / fb.width : 0.5;
		xde_toggle_maximize(toplevel);
		server->grab_x = rel * toplevel->saved.width;
		server->grab_y = server->press_y - fb.y;
	} else if (toplevel->snap) { /* same for a snapped window: back to its floating size */
		double dx = server->cursor->x - server->press_x, dy = server->cursor->y - server->press_y;
		if (dx * dx + dy * dy < 25) return;
		struct wlr_box fb = frame_box(toplevel);
		double rel = fb.width ? (server->press_x - fb.x) / fb.width : 0.5;
		toplevel->snap = 0;
		tl_set_tiled(toplevel, WLR_EDGE_NONE);
		tl_set_size(toplevel, toplevel->saved.width, toplevel->saved.height - frame_th(toplevel));
		deco_update(toplevel);
		server->grab_x = rel * toplevel->saved.width;
		server->grab_y = server->press_y - fb.y;
	}
	struct wlr_box b = frame_box(toplevel);
	b.x = server->cursor->x - server->grab_x;
	b.y = server->cursor->y - server->grab_y;
	int dx = magnet(toplevel, b, false, true, true), dy = magnet(toplevel, b, true, true, true);
	tl_move(toplevel, b.x + dx, b.y + dy);
	toplevel->user_moved = true;
	snap_track(server);
}

static void process_cursor_resize(struct xde_server *server) {
	struct xde_toplevel *toplevel = server->grabbed_toplevel;
	double border_x = server->cursor->x - server->grab_x;
	double border_y = server->cursor->y - server->grab_y;
	int new_left = server->grab_geobox.x;
	int new_right = server->grab_geobox.x + server->grab_geobox.width;
	int new_top = server->grab_geobox.y;
	int new_bottom = server->grab_geobox.y + server->grab_geobox.height;
	int th = frame_th(toplevel);
	int min_w = toplevel->ssd ? 3 * XDE_BTN_W + 40 : 1, min_h = th + 1;
	uint32_t e = server->resize_edges;
	struct wlr_box b = server->grab_geobox; /* where the mouse alone would put it */
	if (e & WLR_EDGE_LEFT) { b.x = border_x; b.width = new_right - b.x; }
	else if (e & WLR_EDGE_RIGHT) b.width = border_x - b.x;
	if (e & WLR_EDGE_TOP) { b.y = border_y; b.height = new_bottom - b.y; }
	else if (e & WLR_EDGE_BOTTOM) b.height = border_y - b.y;
	border_x += magnet(toplevel, b, false, e & WLR_EDGE_LEFT, e & WLR_EDGE_RIGHT);
	border_y += magnet(toplevel, b, true, e & WLR_EDGE_TOP, e & WLR_EDGE_BOTTOM);

	if (server->resize_edges & WLR_EDGE_TOP) {
		new_top = border_y;
		if (new_top > new_bottom - min_h) new_top = new_bottom - min_h;
	} else if (server->resize_edges & WLR_EDGE_BOTTOM) {
		new_bottom = border_y;
		if (new_bottom < new_top + min_h) new_bottom = new_top + min_h;
	}
	if (server->resize_edges & WLR_EDGE_LEFT) {
		new_left = border_x;
		if (new_left > new_right - min_w) new_left = new_right - min_w;
	} else if (server->resize_edges & WLR_EDGE_RIGHT) {
		new_right = border_x;
		if (new_right < new_left + min_w) new_right = new_left + min_w;
	}
	tl_move(toplevel, new_left, new_top);
	tl_set_size(toplevel,
		new_right - new_left, new_bottom - new_top - th);
}

#define DESK_MOTION_MS 16

/* Hand the held back position to the shell (before a click, or when the timer ends). */
static void desk_flush(struct xde_server *server) {
	if (!server->desk_pending) return;
	server->desk_pending = false;
	server->desk_quiet = false;
	if (server->seat->pointer_state.focused_surface != server->desk_surf) return;
	server->desk_sent = server->desk_time;
	wlr_seat_pointer_notify_motion(server->seat, server->desk_time, server->desk_sx, server->desk_sy);
	wlr_seat_pointer_notify_frame(server->seat);
}

static int desk_timeout(void *data) {
	struct xde_server *server = data;
	server->desk_armed = false;
	desk_flush(server);
	return 0;
}

/* Desktop icons only need the pointer for hover: true when this motion waits. */
static bool desk_hold(struct xde_server *server, struct wlr_surface *surface,
		uint32_t time, double sx, double sy) {
	struct wlr_seat_pointer_state *ps = &server->seat->pointer_state;
	if (ps->focused_surface != surface || ps->button_count > 0 || !low_layer(surface)) return false;
	if (!server->desk_armed && time - server->desk_sent >= DESK_MOTION_MS) {
		server->desk_sent = time;
		return false;
	}
	if (!server->desk_armed) {
		if (!server->desk_timer)
			server->desk_timer = wl_event_loop_add_timer(
				wl_display_get_event_loop(server->wl_display), desk_timeout, server);
		if (!server->desk_timer) return false;
		wl_event_source_timer_update(server->desk_timer, DESK_MOTION_MS);
		server->desk_armed = true;
	}
	server->desk_surf = surface;
	server->desk_sx = sx;
	server->desk_sy = sy;
	server->desk_time = time;
	server->desk_pending = true;
	server->desk_quiet = true; /* no wl_pointer.frame for it either */
	return true;
}

static uint32_t now_msec(void);
static void process_cursor_motion(struct xde_server *server, uint32_t time) {
	server->desk_pending = server->desk_quiet = false; /* newer position below */
	if (server->locked) { xde_lock_pointer(server, time); return; }
	if (server->cursor_mode == XDE_CURSOR_MOVE) {
		process_cursor_move(server);
		return;
	} else if (server->cursor_mode == XDE_CURSOR_RESIZE) {
		process_cursor_resize(server);
		return;
	}

	double sx, sy;
	struct wlr_seat *seat = server->seat;
	struct wlr_seat_pointer_state *ps = &seat->pointer_state;
	if (server->grab_surf && ps->button_count > 0 && ps->focused_surface == server->grab_surf) {
		wlr_seat_pointer_notify_motion(seat, time, server->cursor->x - server->grab_ox,
			server->cursor->y - server->grab_oy);
		return;
	}
	server->grab_surf = NULL;
	struct wlr_surface *surface = NULL;
	struct xde_toplevel *toplevel = desktop_toplevel_at(server,
			server->cursor->x, server->cursor->y, &surface, &sx, &sy);
	if (server->drag) { xde_drag_motion(server, time, surface, sx, sy); return; }
	struct xde_toplevel *et = NULL;
	uint32_t edges = toplevel ? inner_edges(toplevel, server->cursor->x, server->cursor->y) :
		low_layer(surface) ? edge_at(server, server->cursor->x, server->cursor->y, &et) : 0;
	if (edges) {
		set_hover(server, NULL, XDE_BTN_NONE);
		wlr_seat_pointer_clear_focus(seat); /* this sets the plain arrow, so it goes first */
		xde_cursor(server, edge_cursor(edges));
		return;
	}

	if (toplevel && !surface) {
		struct wlr_box b = frame_box(toplevel);
		int btn = deco_button_at(toplevel, server->cursor->x - b.x, server->cursor->y - b.y);
		set_hover(server, toplevel, btn >= 0 ? btn : XDE_BTN_NONE);
	} else {
		set_hover(server, NULL, XDE_BTN_NONE);
	}
	if (!surface) {
		wlr_seat_pointer_clear_focus(seat);
		xde_cursor(server, "default");
		return;
	}
	if (desk_hold(server, surface, time, sx, sy)) return;
	wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
	wlr_seat_pointer_notify_motion(seat, time, sx, sy);
	xde_constraint_check(server); /* the mouse may have entered a locked area */
}
void xde_process_motion(struct xde_server *server, uint32_t time) { process_cursor_motion(server, time); }
void xde_pointer_refresh(struct xde_server *server) { process_cursor_motion(server, now_msec()); }

static void server_cursor_motion(struct wl_listener *listener, void *data) {
	struct xde_server *server =
		wl_container_of(listener, server, cursor_motion);
	struct wlr_pointer_motion_event *event = data;
	xde_pointer_move(server, &event->pointer->base, event->time_msec,
		event->delta_x, event->delta_y, event->unaccel_dx, event->unaccel_dy);
}

static void server_cursor_motion_absolute(
		struct wl_listener *listener, void *data) {
	struct xde_server *server =
		wl_container_of(listener, server, cursor_motion_absolute);
	struct wlr_pointer_motion_absolute_event *event = data;
	/* tablets and VM mice: same path, so lock and confine hold for them too */
	double lx, ly;
	wlr_cursor_absolute_to_layout_coords(server->cursor, &event->pointer->base, event->x, event->y, &lx, &ly);
	double dx = lx - server->cursor->x, dy = ly - server->cursor->y;
	xde_pointer_move(server, &event->pointer->base, event->time_msec, dx, dy, dx, dy);
}

static void title_button_action(struct xde_toplevel *t, int btn) {
	switch (btn) {
	case XDE_BTN_CLOSE: tl_send_close(t); break;
	case XDE_BTN_MAX: xde_toggle_maximize(t); break;
	case XDE_BTN_MIN: xde_minimize(t); break;
	}
}

static void server_cursor_button(struct wl_listener *listener, void *data) {
	struct xde_server *server =
		wl_container_of(listener, server, cursor_button);
	struct wlr_pointer_button_event *event = data;
	if (xde_activity(server) && event->state == WL_POINTER_BUTTON_STATE_PRESSED) return; /* only woke the screens */
	bool pressed = event->state == WL_POINTER_BUTTON_STATE_PRESSED;
	double cx = server->cursor->x, cy = server->cursor->y;
	desk_flush(server); /* the shell must click where the mouse really is */
	if (server->locked) { /* only the lock screen, no window tricks */
		reset_cursor_mode(server);
		wlr_seat_pointer_notify_button(server->seat, event->time_msec, event->button, event->state);
		return;
	}

	if (!pressed) {
		if (server->btn_win) { /* click completes only if released on the same button */
			struct xde_toplevel *t = server->btn_win;
			struct wlr_box b = frame_box(t);
			int btn = deco_button_at(t, cx - b.x, cy - b.y);
			int was = t->press_btn;
			server->btn_win = NULL;
			t->press_btn = XDE_BTN_NONE;
			deco_update(t);
			if (btn == was) title_button_action(t, btn);
			return;
		}
		wlr_seat_pointer_notify_button(server->seat,
				event->time_msec, event->button, event->state);
		bool was_grab = server->cursor_mode != XDE_CURSOR_PASSTHROUGH;
		if (server->cursor_mode == XDE_CURSOR_MOVE) snap_drop(server);
		reset_cursor_mode(server);
		if (was_grab) process_cursor_motion(server, event->time_msec); /* the right cursor for this place */
		if (server->grab_surf && server->seat->pointer_state.button_count == 0) {
			server->grab_surf = NULL; /* hand the pointer to whatever is under it now */
			process_cursor_motion(server, event->time_msec);
		}
		return;
	}
	if (server->drag) { /* a second button during a drag does nothing */
		wlr_seat_pointer_notify_button(server->seat, event->time_msec, event->button, event->state);
		return;
	}
	server->super_tap = false; /* Super+drag is not a Start tap */
	{
		struct wlr_seat_pointer_state *ps = &server->seat->pointer_state;
		if (ps->focused_surface && server->cursor_mode == XDE_CURSOR_PASSTHROUGH && !server->grab_surf) {
			server->grab_surf = ps->focused_surface;
			server->grab_ox = cx - ps->sx;
			server->grab_oy = cy - ps->sy;
		}
	}

	double sx, sy;
	struct wlr_surface *surface = NULL;
	struct xde_toplevel *toplevel = desktop_toplevel_at(server, cx, cy, &surface, &sx, &sy);
	if (!toplevel && surface) { /* layer-shell surface (bar, menu...) */
		struct wlr_layer_surface_v1 *ls =
			wlr_layer_surface_v1_try_from_wlr_surface(wlr_surface_get_root_surface(surface));
		if (ls && ls->current.layer <= ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM &&
				event->button == 0x110) { /* window edge beats the desktop under it */
			struct xde_toplevel *et = NULL;
			uint32_t edges = edge_at(server, cx, cy, &et);
			if (edges) {
				focus_toplevel(et);
				begin_interactive(et, XDE_CURSOR_RESIZE, edges);
				return;
			}
		}
		if (ls && ls->current.layer <= ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM &&
				ls->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE)
			focus_desktop(server, ls->surface);
		wlr_seat_pointer_notify_button(server->seat,
				event->time_msec, event->button, event->state);
		return;
	}
	if (!toplevel) {
		struct xde_toplevel *et = NULL;
		uint32_t edges = edge_at(server, cx, cy, &et);
		if (edges && event->button == 0x110) {
			focus_toplevel(et);
			begin_interactive(et, XDE_CURSOR_RESIZE, edges);
		} else if (server->layer_kb) {
			xde_kb_restore(server); /* click on the desktop closes the menu */
		}
		return;
	}
	focus_toplevel(toplevel);

	struct wlr_keyboard *kb = wlr_seat_get_keyboard(server->seat);
	uint32_t km = kb ? wlr_keyboard_get_modifiers(kb) : 0;
	bool alt = (km & (WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO)) || server->fake_alt;
	if (alt && (event->button == 0x110 || event->button == 0x111)) {
		if (event->button == 0x110 /* BTN_LEFT */) {
			begin_interactive(toplevel, XDE_CURSOR_MOVE, 0);
		} else { /* BTN_RIGHT: resize from the nearest edge or corner, like KDE */
			struct wlr_box fb = frame_box(toplevel);
			double rx = fb.width ? (cx - fb.x) / fb.width : 1, ry = fb.height ? (cy - fb.y) / fb.height : 1;
			uint32_t e = 0;
			if (rx < 1 / 3.0) e |= WLR_EDGE_LEFT; else if (rx > 2 / 3.0) e |= WLR_EDGE_RIGHT;
			if (ry < 1 / 3.0) e |= WLR_EDGE_TOP; else if (ry > 2 / 3.0) e |= WLR_EDGE_BOTTOM;
			begin_interactive(toplevel, XDE_CURSOR_RESIZE, e ? e : WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT);
		}
		return;
	}
	/* thin grab band just inside the frame of our own (SSD) windows */
	uint32_t in_e = event->button == 0x110 ? inner_edges(toplevel, cx, cy) : 0;
	if (in_e) {
		begin_interactive(toplevel, XDE_CURSOR_RESIZE, in_e);
		return;
	}

	if (!surface) { /* our decoration */
		struct wlr_box b = frame_box(toplevel);
		int btn = deco_button_at(toplevel, cx - b.x, cy - b.y);
		if (event->button != 0x110) return;
		if (btn >= 0) {
			server->btn_win = toplevel;
			toplevel->press_btn = btn;
			toplevel->hover_btn = btn;
			deco_update(toplevel);
		} else if (btn == XDE_BTN_NONE) { /* title area: double click maximizes */
			if (server->last_title_win == toplevel &&
					event->time_msec - server->last_title_click < 400) {
				server->last_title_win = NULL;
				xde_toggle_maximize(toplevel);
			} else {
				server->last_title_win = toplevel;
				server->last_title_click = event->time_msec;
				begin_interactive(toplevel, XDE_CURSOR_MOVE, 0);
			}
		}
		return;
	}
	wlr_seat_pointer_notify_button(server->seat,
			event->time_msec, event->button, event->state);
}

static void server_cursor_axis(struct wl_listener *listener, void *data) {
	/* This event is forwarded by the cursor when a pointer emits an axis event,
	 * for example when you move the scroll wheel. */
	struct xde_server *server =
		wl_container_of(listener, server, cursor_axis);
	struct wlr_pointer_axis_event *event = data;
	xde_activity(server);
	desk_flush(server);
	/* Notify the client with pointer focus of the axis event. */
	double k = server->mouse.scroll;
	wlr_seat_pointer_notify_axis(server->seat,
			event->time_msec, event->orientation, event->delta * k,
			(int32_t)lround(event->delta_discrete * k), event->source, event->relative_direction);
}

static void server_cursor_frame(struct wl_listener *listener, void *data) {
	/* This event is forwarded by the cursor when a pointer emits an frame
	 * event. Frame events are sent after regular pointer events to group
	 * multiple events together. For instance, two axis events may happen at the
	 * same time, in which case a frame event won't be sent in between. */
	struct xde_server *server =
		wl_container_of(listener, server, cursor_frame);
	if (server->desk_quiet) { /* the motion of this frame is being held back */
		server->desk_quiet = false;
		return;
	}
	/* Notify the client with pointer focus of the frame event. */
	wlr_seat_pointer_notify_frame(server->seat);
}

static void output_frame(struct wl_listener *listener, void *data) {
	/* This function is called every time an output is ready to display a frame,
	 * generally at the output's refresh rate (e.g. 60Hz). */
	struct xde_output *output = wl_container_of(listener, output, frame);
	game_output_frame(output); /* scene commit + tearing/VRR for games */
}

static void output_request_state(struct wl_listener *listener, void *data) {
	/* This function is called when the backend requests a new state for
	 * the output. For example, Wayland and X11 backends request a new mode
	 * when the output window is resized. */
	struct xde_output *output = wl_container_of(listener, output, request_state);
	const struct wlr_output_event_request_state *event = data;
	wlr_output_commit_state(output->wlr_output, event->state);
}

static void output_destroy(struct wl_listener *listener, void *data) {
	struct xde_output *output = wl_container_of(listener, output, destroy);
	struct xde_toplevel *ft;
	wl_list_for_each(ft, &output->server->toplevels, link)
		if (ft->fullscreen && ft->fs_output == output->wlr_output) {
			ft->fs_output = NULL; /* nothing to come back to */
			xde_set_fullscreen(ft, false, NULL);
		}
	/* unplugged: its bar and popups get "closed", the client recreates
	 * nothing for a monitor that is gone */
	struct xde_layer *ly, *tmp;
	wl_list_for_each_safe(ly, tmp, &output->server->layers, link) {
		if (ly->layer_surface->output == output->wlr_output) {
			ly->layer_surface->output = NULL;
			wlr_layer_surface_v1_destroy(ly->layer_surface);
		}
	}

	output_copy_finish(output);
	wl_list_remove(&output->frame.link);
	wl_list_remove(&output->request_state.link);
	wl_list_remove(&output->destroy.link);
	wl_list_remove(&output->link);
	free(output);
}

/* Monitors came or went (or moved): recompute every usable area and bring
 * windows that ended up outside every monitor onto one. */
static void layout_change(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(listener, server, layout_change);
	/* mid apply the layout passes through odd states (wlroots re-packs auto
	 * placed outputs): react once, to the final one */
	if (wl_list_empty(&server->outputs) || server->out_applying) return;
	xde_lock_layout(server);
	struct xde_toplevel *ft;
	wl_list_for_each(ft, &server->toplevels, link) {
		if (!ft->fullscreen) continue;
		struct wlr_box ob;
		wlr_output_layout_get_box(server->output_layout, ft->fs_output, &ob);
		if (wlr_box_empty(&ob)) { xde_set_fullscreen(ft, false, NULL); continue; }
		tl_move(ft, ob.x, ob.y);
		tl_set_size(ft, ob.width, ob.height);
	}
	/* Remember the connector before recomputing its work area. A window
	 * center may land on a different monitor when the tiles are reordered. */
	struct xde_output *xo;
	wl_list_for_each(xo, &server->outputs, link) {
		xo->previous = xo->usable;
		struct wlr_box full;
		wlr_output_layout_get_box(server->output_layout, xo->wlr_output, &full);
		if (wlr_box_empty(&full)) { xo->usable = full; continue; }
		server->out_applying = true;
		layers_arrange(xo);
		server->out_applying = false;
	}
	wallpaper_update(server, false);
	outputs_publish(server);
	ws_outputs(server);
	wlr_cursor_warp_closest(server->cursor, NULL, server->cursor->x, server->cursor->y);
	struct wlr_output *dst = wlr_output_layout_output_at(server->output_layout,
		server->cursor->x, server->cursor->y);
	if (!dst) dst = wlr_output_layout_get_center_output(server->output_layout);
	struct xde_output *fallback = output_for(server, dst);
	if (!fallback) return;
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		if (t->fullscreen) continue;
		deco_rescale(t);
		struct wlr_box fb = frame_box(t);
		double cx = fb.x + fb.width / 2.0, cy = fb.y + fb.height / 2.0;
		struct xde_output *home = NULL;
		wl_list_for_each(xo, &server->outputs, link) {
			if (wlr_box_contains_point(&xo->previous, cx, cy)) { home = xo; break; }
		}
		if (!home) home = output_for(server, wlr_output_layout_output_at(server->output_layout, cx, cy));
		bool lost = !home || wlr_box_empty(&home->usable);
		if (lost) home = fallback;
		struct wlr_box u = home->usable;
		if (wlr_box_empty(&u)) continue;
		int dx = u.x - home->previous.x, dy = u.y - home->previous.y;
		if (!lost && !dx && !dy && u.width == home->previous.width && u.height == home->previous.height)
			continue;
		if (t->maximized || t->snap) {
			t->saved.x = lost ? u.x : t->saved.x + dx;
			t->saved.y = lost ? u.y : t->saved.y + dy;
			if (t->snap) u = snap_box(u, t->snap);
			place(t, u);
			continue;
		}
		int nx = lost ? u.x + (u.width - fb.width) / 2 : fb.x + dx;
		int ny = lost ? u.y + (u.height - fb.height) / 2 : fb.y + dy;
		if (nx + fb.width > u.x + u.width) nx = u.x + u.width - fb.width;
		if (ny + fb.height > u.y + u.height) ny = u.y + u.height - fb.height;
		tl_move(t, nx < u.x ? u.x : nx, ny < u.y ? u.y : ny);
		if (u.height > u.width && fb.width > u.width)
			tl_set_size(t, u.width, fb.height - frame_th(t));
	}
}

static void server_new_output(struct wl_listener *listener, void *data) {
	/* This event is raised by the backend when a new output (aka a display or
	 * monitor) becomes available. */
	struct xde_server *server =
		wl_container_of(listener, server, new_output);
	struct wlr_output *wlr_output = data;

	/* Configures the output created by the backend to use our allocator
	 * and our renderer. Must be done once, before committing the output */
	if (!wlr_output_init_render(wlr_output, server->allocator, server->renderer)) return;

	/* The output may be disabled, switch it on. */
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);

	/* Some backends don't have modes. DRM+KMS does, and we need to set a mode
	 * before we can use the output. The mode is a tuple of (width, height,
	 * refresh rate), and each monitor supports only a specific set of modes. We
	 * just pick the monitor's preferred mode, a more sophisticated compositor
	 * would let the user configure it. */
	struct wlr_output_mode *mode = wlr_output_preferred_mode(wlr_output);
	if (mode != NULL) {
		wlr_output_state_set_mode(&state, mode);
	}
	/* what the user picked in Settings last time for this connector */
	int sx, sy;
	bool off = outputs_restore(server, wlr_output, &state, &sx, &sy);
	struct xde_output *other;
	bool have_other = false;
	wl_list_for_each(other, &server->outputs, link)
		if (wlr_output_layout_get(server->output_layout, other->wlr_output)) have_other = true;
	struct xde_output *output = calloc(1, sizeof(*output));
	output->wlr_output = wlr_output;
	output->server = server;
	output->temporary = off && !have_other;
	if (off && have_other) {
		wlr_output_state_finish(&state);
		wlr_output_state_init(&state);
		wlr_output_state_set_enabled(&state, false);
	} else off = false;

	if (!output_modeset(output, &state, false)) {
		wlr_log(WLR_ERROR, "%s: modeset failed, keeping it out of the desktop", wlr_output->name);
		off = true;
	}
	wlr_output_state_finish(&state);

	/* Sets up a listener for the frame event. */
	output->frame.notify = output_frame;
	wl_signal_add(&wlr_output->events.frame, &output->frame);

	/* Sets up a listener for the state request event. */
	output->request_state.notify = output_request_state;
	wl_signal_add(&wlr_output->events.request_state, &output->request_state);

	/* Sets up a listener for the destroy event. */
	output->destroy.notify = output_destroy;
	wl_signal_add(&wlr_output->events.destroy, &output->destroy);

	wl_list_insert(&server->outputs, &output->link);
	if (off) { /* the user switched this one off in Settings: keep it so */
		outputs_publish(server);
		return;
	}

	/* Adds this to the output layout. The add_auto function arranges outputs
	 * from left-to-right in the order they appear. A more sophisticated
	 * compositor would let the user configure the arrangement of outputs in the
	 * layout.
	 *
	 * The output layout utility automatically adds a wl_output global to the
	 * display, which Wayland clients can see to find out information about the
	 * output (such as DPI, scale factor, manufacturer, etc).
	 */
	struct wlr_output_layout_output *l_output = sx != INT32_MIN ?
		wlr_output_layout_add(server->output_layout, wlr_output, sx, sy) :
		wlr_output_layout_add_auto(server->output_layout, wlr_output);
	struct wlr_scene_output *scene_output = wlr_scene_output_create(server->scene, wlr_output);
	wlr_scene_output_layout_add_output(server->scene_layout, l_output, scene_output);
	wlr_output_layout_get_box(server->output_layout, wlr_output, &output->usable);
	layers_arrange(output);
	/* Start with a visible pointer: wlroots shows nothing until an image is
	 * set, which used to wait for the first mouse move. Park it in the middle
	 * of the main display (xde.conf primary), else of the first screen. */
	{
		char prim[64];
		themefile_conf_get(server->config_path, "primary", prim, sizeof(prim), "");
		bool outside = !wlr_output_layout_output_at(server->output_layout,
			server->cursor->x, server->cursor->y);
		if (outside || (!server->cursor_placed && !strcmp(prim, wlr_output->name))) {
			struct wlr_box ob = output->usable;
			wlr_cursor_warp(server->cursor, NULL, ob.x + ob.width / 2.0, ob.y + ob.height / 2.0);
			if (!strcmp(prim, wlr_output->name)) server->cursor_placed = true;
		}
		xde_cursor(server, "default");
	}
	/* Connector enumeration order must not override a saved off switch. */
	if (!output->temporary) wl_list_for_each(other, &server->outputs, link) {
		if (!other->temporary) continue;
		struct wlr_output_state disable;
		wlr_output_state_init(&disable);
		wlr_output_state_set_enabled(&disable, false);
		if (output_modeset(other, &disable, false)) {
			other->temporary = false;
			wlr_output_layout_remove(server->output_layout, other->wlr_output);
		}
		wlr_output_state_finish(&disable);
	}
}

static void ftl_activate(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, ftl_activate);
	focus_toplevel(t);
}

static void ftl_minimize(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, ftl_minimize);
	struct wlr_foreign_toplevel_handle_v1_minimized_event *ev = data;
	if (ev->minimized && !t->minimized) xde_minimize(t);
	else if (!ev->minimized && t->minimized) focus_toplevel(t);
}

static void ftl_maximize(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, ftl_maximize);
	struct wlr_foreign_toplevel_handle_v1_maximized_event *ev = data;
	if (ev->maximized != t->maximized) xde_toggle_maximize(t);
}

static void ftl_close(struct wl_listener *l, void *data) {
	struct xde_toplevel *t = wl_container_of(l, t, ftl_close);
	tl_send_close(t);
}

static void ftl_create(struct xde_toplevel *t) {
	t->ftl = wlr_foreign_toplevel_handle_v1_create(t->server->ftl_mgr);
	if (!t->ftl) return;
	if (tl_title(t)) wlr_foreign_toplevel_handle_v1_set_title(t->ftl, tl_title(t));
	if (tl_app_id(t)) wlr_foreign_toplevel_handle_v1_set_app_id(t->ftl, tl_app_id(t));
	t->ftl_activate.notify = ftl_activate;
	wl_signal_add(&t->ftl->events.request_activate, &t->ftl_activate);
	t->ftl_minimize.notify = ftl_minimize;
	wl_signal_add(&t->ftl->events.request_minimize, &t->ftl_minimize);
	t->ftl_maximize.notify = ftl_maximize;
	wl_signal_add(&t->ftl->events.request_maximize, &t->ftl_maximize);
	t->ftl_close.notify = ftl_close;
	wl_signal_add(&t->ftl->events.request_close, &t->ftl_close);
	ws_ftl(t);
}

static void ftl_destroy(struct xde_toplevel *t) {
	if (!t->ftl) return;
	wl_list_remove(&t->ftl_activate.link);
	wl_list_remove(&t->ftl_minimize.link);
	wl_list_remove(&t->ftl_maximize.link);
	wl_list_remove(&t->ftl_close.link);
	wlr_foreign_toplevel_handle_v1_destroy(t->ftl);
	t->ftl = NULL;
}

void xde_toplevel_map(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, map);
	struct xde_server *server = toplevel->server;
	wl_list_insert(&server->toplevels, &toplevel->link);

	/* New windows open on the main display (games too, never on a side
	 * screen just because the mouse was there), dialogs over their parent.
	 * Centered, cascading by 32 px so they never stack exactly. */
	struct xde_toplevel *parent = NULL;
	if (toplevel->xw && toplevel->xw->parent) parent = toplevel->xw->parent->data;
	else if (toplevel->xdg_toplevel && toplevel->xdg_toplevel->parent) {
		struct xde_toplevel *p;
		wl_list_for_each(p, &server->toplevels, link)
			if (p->xdg_toplevel == toplevel->xdg_toplevel->parent) { parent = p; break; }
	}
	toplevel->ws = parent && parent != toplevel ? parent->ws : server->ws;
	ws_show(toplevel);
	struct wlr_output *out = NULL;
	if (parent && parent != toplevel) {
		struct wlr_box pb = frame_box(parent);
		out = wlr_output_layout_output_at(server->output_layout, pb.x + pb.width / 2.0, pb.y + pb.height / 2.0);
	}
	if (!out) out = xde_primary_output(server);
	if (!out) out = wlr_output_layout_output_at(server->output_layout, server->cursor->x, server->cursor->y);
	struct wlr_box ob = {0};
	struct xde_output *xo = output_for(server, out);
	if (xo && xo->usable.width > 0) ob = xo->usable;
	else wlr_output_layout_get_box(server->output_layout, out, &ob);
	if (toplevel->xw) xwl_save_icon(toplevel);
	if (toplevel->fullscreen) goto placed;
	if (toplevel->xw && (toplevel->xw->fullscreen || (!toplevel->ssd && out))) {
		/* X games: fullscreen asked before map, or a borderless window the
		 * size of a whole screen (fake fullscreen): real fullscreen on the main display */
		struct wlr_box full;
		wlr_output_layout_get_box(server->output_layout, out, &full);
		bool screen_sized = false;
		struct xde_output *o;
		wl_list_for_each(o, &server->outputs, link) {
			struct wlr_box b;
			wlr_output_layout_get_box(server->output_layout, o->wlr_output, &b);
			if (b.width > 0 && toplevel->xw->width == b.width && toplevel->xw->height == b.height &&
					toplevel->xw->x == b.x && toplevel->xw->y == b.y) screen_sized = true;
		}
		if (toplevel->xw->fullscreen || screen_sized) {
			xde_set_fullscreen(toplevel, true, out);
			goto placed;
		}
	}
	struct wlr_box fb = frame_box(toplevel);
	int off = (server->cascade++ % 6) * 32;
	int x = ob.x + (ob.width - fb.width) / 2 + off - 80;
	int y = ob.y + (ob.height - fb.height) / 2 + off - 80;
	if (parent && parent != toplevel) { /* dialog: centered over its window */
		struct wlr_box pb = frame_box(parent);
		x = pb.x + (pb.width - fb.width) / 2;
		y = pb.y + (pb.height - fb.height) / 2;
		if (x + fb.width > ob.x + ob.width) x = ob.x + ob.width - fb.width;
		if (y + fb.height > ob.y + ob.height) y = ob.y + ob.height - fb.height;
	}
	if (x < ob.x) x = ob.x;
	if (y < ob.y) y = ob.y;
	tl_move(toplevel, x, y);
	/* bigger than the free area (small or portrait screen, or a tall default
	 * like Settings over a bar): shrink to fit so nothing hides under the taskbar */
	if (ob.width > 0 && (fb.width > ob.width || fb.height > ob.height)) {
		int nw = fb.width < ob.width ? fb.width : ob.width, nh = fb.height < ob.height ? fb.height : ob.height;
		tl_move(toplevel, ob.x + (ob.width - nw) / 2, ob.y + (ob.height - nh) / 2);
		tl_set_size(toplevel, nw, nh - frame_th(toplevel));
	}
placed:
	deco_update(toplevel);
	ftl_create(toplevel);

	focus_toplevel(toplevel);
}

static void focus_next(struct xde_server *server) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		if (!t->minimized && t->ws == server->ws) {
			focus_toplevel(t);
			return;
		}
	}
	/* no window left: the desktop takes the keyboard back (menus keep theirs) */
	if (!server->layer_kb && !server->locked) xde_kb_enter(server, server->desktop_kb);
}

void xde_toplevel_unmap(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, unmap);
	struct xde_server *server = toplevel->server;

	if (toplevel == server->grabbed_toplevel) {
		reset_cursor_mode(server);
	}
	if (toplevel->fs_output) wlr_output_schedule_frame(toplevel->fs_output); /* VRR off */
	if (server->hover == toplevel) server->hover = NULL;
	if (server->btn_win == toplevel) server->btn_win = NULL;
	if (server->last_title_win == toplevel) server->last_title_win = NULL;
	switcher_forget(server, toplevel);
	wl_list_remove(&toplevel->link);
	ftl_destroy(toplevel);
	if (server->focused == toplevel) {
		server->focused = NULL;
		focus_next(server);
	}
}

static void configure_decoration(struct wlr_xdg_toplevel_decoration_v1 *d) {
	/* Browsers drawing their own frame explicitly request client-side mode. */
	wlr_xdg_toplevel_decoration_v1_set_mode(d,
		d->requested_mode == WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE ?
		WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE :
		WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void xdg_toplevel_commit(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, commit);
	struct wlr_xdg_toplevel *xt = toplevel->xdg_toplevel;

	if (xt->base->initial_commit) {
		/* Ask for server side decorations: our own title bars. */
		if (toplevel->decoration) {
			configure_decoration(toplevel->decoration);
		}
		if (xt->requested.fullscreen) /* games often ask before mapping */
			xde_set_fullscreen(toplevel, true, xt->requested.fullscreen_output);
		else
			wlr_xdg_toplevel_set_size(xt, 0, 0);
		return;
	}
	toplevel->ssd = toplevel->decoration && toplevel->decoration->current.mode ==
		WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE;
	deco_update(toplevel);
}

static void deco_handle_request_mode(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, deco_request_mode);
	if (tl_ready(t)) {
		configure_decoration(t->decoration);
	}
}

static void deco_handle_destroy(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, deco_destroy);
	wl_list_remove(&t->deco_request_mode.link);
	wl_list_remove(&t->deco_destroy.link);
	t->decoration = NULL;
	t->ssd = false;
	deco_update(t);
}

static void server_new_decoration(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(listener, server, new_decoration);
	struct wlr_xdg_toplevel_decoration_v1 *deco = data;
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->all_toplevels, all_link) {
		if (t->xdg_toplevel != deco->toplevel) continue;
		t->decoration = deco;
		t->deco_request_mode.notify = deco_handle_request_mode;
		wl_signal_add(&deco->events.request_mode, &t->deco_request_mode);
		t->deco_destroy.notify = deco_handle_destroy;
		wl_signal_add(&deco->events.destroy, &t->deco_destroy);
		if (deco->toplevel->base->initialized) {
			configure_decoration(deco);
		}
		return;
	}
}

void xde_toplevel_set_title(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, set_title);
	if (t->ftl && tl_title(t))
		wlr_foreign_toplevel_handle_v1_set_title(t->ftl, tl_title(t));
	deco_update(t);
}

void xde_toplevel_set_app_id(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, set_app_id);
	if (t->ftl && tl_app_id(t))
		wlr_foreign_toplevel_handle_v1_set_app_id(t->ftl, tl_app_id(t));
	free(t->icon); /* another app, another icon */
	t->icon = NULL;
	t->title_w = -1;
	deco_update(t);
}

void xde_toplevel_destroy(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, destroy);

	if (toplevel->decoration) {
		wl_list_remove(&toplevel->deco_request_mode.link);
		wl_list_remove(&toplevel->deco_destroy.link);
	}
	wl_list_remove(&toplevel->all_link);
	wl_list_remove(&toplevel->map.link);
	wl_list_remove(&toplevel->unmap.link);
	wl_list_remove(&toplevel->commit.link);
	wl_list_remove(&toplevel->destroy.link);
	wl_list_remove(&toplevel->request_move.link);
	wl_list_remove(&toplevel->request_resize.link);
	wl_list_remove(&toplevel->request_maximize.link);
	wl_list_remove(&toplevel->request_fullscreen.link);
	wl_list_remove(&toplevel->request_minimize.link);
	wl_list_remove(&toplevel->set_title.link);
	wl_list_remove(&toplevel->set_app_id.link);
	if (toplevel->xw) {
		wl_list_remove(&toplevel->xw_associate.link);
		wl_list_remove(&toplevel->xw_dissociate.link);
		wl_list_remove(&toplevel->xw_req_configure.link);
		wl_list_remove(&toplevel->xw_req_activate.link);
		toplevel->xw->data = NULL;
	}
	wlr_scene_node_destroy(&toplevel->scene_tree->node);
	free(toplevel->title_text);
	free(toplevel->icon);
	free(toplevel);
}

static void begin_interactive(struct xde_toplevel *toplevel,
		enum xde_cursor_mode mode, uint32_t edges) {
	struct xde_server *server = toplevel->server;
	double cx = server->cursor->x, cy = server->cursor->y;

	if (toplevel->fullscreen) return;
	if (toplevel->maximized && mode != XDE_CURSOR_MOVE) return;
	if (toplevel->snap && mode == XDE_CURSOR_RESIZE) { /* resizing frees a snapped window */
		toplevel->snap = 0;
		tl_set_tiled(toplevel, WLR_EDGE_NONE);
		deco_update(toplevel);
	}
	snap_end(server);
	server->press_x = cx;
	server->press_y = cy;
	server->grabbed_toplevel = toplevel;
	server->cursor_mode = mode;
	xde_constraint_check(server);

	struct wlr_box fb = frame_box(toplevel);
	if (mode == XDE_CURSOR_MOVE) {
		server->grab_x = cx - fb.x;
		server->grab_y = cy - fb.y;
	} else {
		double border_x = fb.x + ((edges & WLR_EDGE_RIGHT) ? fb.width : 0);
		double border_y = fb.y + ((edges & WLR_EDGE_BOTTOM) ? fb.height : 0);
		server->grab_x = cx - border_x;
		server->grab_y = cy - border_y;
		server->grab_geobox = fb;
		server->resize_edges = edges;
	}
}

void xde_toplevel_request_move(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, request_move);
	begin_interactive(toplevel, XDE_CURSOR_MOVE, 0);
}

static void xdg_toplevel_request_resize(struct wl_listener *listener, void *data) {
	struct wlr_xdg_toplevel_resize_event *event = data;
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, request_resize);
	begin_interactive(toplevel, XDE_CURSOR_RESIZE, event->edges);
}

/* on: where to maximize, NULL = the screen the window is on */
static void toggle_maximize(struct xde_toplevel *t, const struct wlr_box *on) {
	if (!tl_ready(t) || t->fullscreen) return;
	if (!t->maximized) {
		struct wlr_box u = on ? *on : usable_for(t);
		t->saved = frame_box(t);
		t->maximized = true;
		place(t, u);
	} else {
		t->maximized = false;
		place(t, t->saved);
	}
	tl_set_maximized(t, t->maximized);
	if (t->ftl) wlr_foreign_toplevel_handle_v1_set_maximized(t->ftl, t->maximized);
	deco_update(t);
}
void xde_toggle_maximize(struct xde_toplevel *t) { toggle_maximize(t, NULL); }

/* The usable area changed (bar appeared, resized...): keep maximized windows filling it. */
void xde_refit_maximized(struct xde_output *output) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &output->server->toplevels, link) {
		if (!t->maximized || t->fullscreen) continue;
		struct wlr_box fb = frame_box(t);
		struct wlr_box ob = {0};
		wlr_output_layout_get_box(output->server->output_layout, output->wlr_output, &ob);
		if (!wlr_box_contains_point(&ob, fb.x + fb.width / 2.0, fb.y + fb.height / 2.0)) continue;
		struct wlr_box u = output->usable;
		tl_move(t, u.x, u.y);
		tl_set_size(t, u.width, u.height - frame_th(t));
	}
}

void xde_minimize(struct xde_toplevel *t) {
	if (t->minimized) return;
	t->minimized = true;
	if (t->xw) wlr_xwayland_surface_set_minimized(t->xw, true);
	if (t->ftl) wlr_foreign_toplevel_handle_v1_set_minimized(t->ftl, true);
	ws_show(t);
	if (t->server->focused == t) {
		tl_set_activated(t, false);
		if (t->ftl) wlr_foreign_toplevel_handle_v1_set_activated(t->ftl, false);
		t->server->focused = NULL;
		focus_next(t->server);
	}
}

/* the app's own minimize button (Steam, CSD apps, X11 iconify) */
void xde_toplevel_request_minimize(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, request_minimize);
	if (!tl_ready(t) || !tl_surface(t) || !tl_surface(t)->mapped) return;
	bool want = t->xw ? ((struct wlr_xwayland_minimize_event *)data)->minimize : true;
	if (want) xde_minimize(t);
	else if (t->minimized) focus_toplevel(t);
}

/* the main display, same rule as the taskbar: xde.conf primary, else the
 * screen at 0,0, else any */
struct wlr_output *xde_primary_output(struct xde_server *server) {
	char prim[64];
	themefile_conf_get(server->config_path, "primary", prim, sizeof(prim), "");
	struct xde_output *o;
	struct wlr_output *origin = NULL, *any = NULL;
	wl_list_for_each(o, &server->outputs, link) {
		struct wlr_output_layout_output *lo = wlr_output_layout_get(server->output_layout, o->wlr_output);
		if ((!o->wlr_output->enabled && !o->dpms_off) || !lo) continue;
		if (prim[0] && !strcmp(o->wlr_output->name, prim)) return o->wlr_output;
		if (lo->x == 0 && lo->y == 0) origin = o->wlr_output;
		any = o->wlr_output;
	}
	return origin ? origin : any;
}

void xde_toplevel_request_maximize(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, request_maximize);
	if (!tl_ready(t)) return;
	bool want = t->xw ? (t->xw->maximized_vert && t->xw->maximized_horz) : t->xdg_toplevel->requested.maximized;
	if (want != t->maximized) {
		xde_toggle_maximize(t);
	} else {
		tl_schedule(t);
	}
}

void xde_toplevel_request_fullscreen(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel =
		wl_container_of(listener, toplevel, request_fullscreen);
	if (toplevel->xw) { xde_set_fullscreen(toplevel, toplevel->xw->fullscreen, NULL); return; }
	struct wlr_xdg_toplevel *xt = toplevel->xdg_toplevel;
	xde_set_fullscreen(toplevel, xt->requested.fullscreen, xt->requested.fullscreen_output);
}

static void server_new_xdg_toplevel(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(listener, server, new_xdg_toplevel);
	struct wlr_xdg_toplevel *xdg_toplevel = data;

	struct xde_toplevel *toplevel = calloc(1, sizeof(*toplevel));
	toplevel->server = server;
	toplevel->xdg_toplevel = xdg_toplevel;
	toplevel->hover_btn = toplevel->press_btn = XDE_BTN_NONE;
	toplevel->title_w = -1;
	toplevel->scene_tree = wlr_scene_tree_create(server->windows);
	toplevel->scene_tree->node.data = toplevel;
	toplevel->xdg_tree = wlr_scene_xdg_surface_create(toplevel->scene_tree, xdg_toplevel->base);
	xdg_toplevel->base->data = toplevel->xdg_tree;
	xde_surface_scale(xdg_toplevel->base->surface, xde_primary_output(server)); /* windows open there */
	wl_list_insert(&server->all_toplevels, &toplevel->all_link);

	toplevel->map.notify = xde_toplevel_map;
	wl_signal_add(&xdg_toplevel->base->surface->events.map, &toplevel->map);
	toplevel->unmap.notify = xde_toplevel_unmap;
	wl_signal_add(&xdg_toplevel->base->surface->events.unmap, &toplevel->unmap);
	toplevel->commit.notify = xdg_toplevel_commit;
	wl_signal_add(&xdg_toplevel->base->surface->events.commit, &toplevel->commit);
	toplevel->destroy.notify = xde_toplevel_destroy;
	wl_signal_add(&xdg_toplevel->events.destroy, &toplevel->destroy);
	toplevel->request_move.notify = xde_toplevel_request_move;
	wl_signal_add(&xdg_toplevel->events.request_move, &toplevel->request_move);
	toplevel->request_resize.notify = xdg_toplevel_request_resize;
	wl_signal_add(&xdg_toplevel->events.request_resize, &toplevel->request_resize);
	toplevel->request_maximize.notify = xde_toplevel_request_maximize;
	wl_signal_add(&xdg_toplevel->events.request_maximize, &toplevel->request_maximize);
	toplevel->request_fullscreen.notify = xde_toplevel_request_fullscreen;
	wl_signal_add(&xdg_toplevel->events.request_fullscreen, &toplevel->request_fullscreen);
	toplevel->request_minimize.notify = xde_toplevel_request_minimize;
	wl_signal_add(&xdg_toplevel->events.request_minimize, &toplevel->request_minimize);
	toplevel->set_title.notify = xde_toplevel_set_title;
	wl_signal_add(&xdg_toplevel->events.set_title, &toplevel->set_title);
	toplevel->set_app_id.notify = xde_toplevel_set_app_id;
	wl_signal_add(&xdg_toplevel->events.set_app_id, &toplevel->set_app_id);
}

static void xdg_popup_commit(struct wl_listener *listener, void *data) {
	/* Called when a new surface state is committed. */
	struct xde_popup *popup = wl_container_of(listener, popup, commit);

	if (popup->xdg_popup->base->initial_commit) {
		/* When an xdg_surface performs an initial commit, the compositor must
		 * reply with a configure so the client can map the surface.
		 * xde sends an empty configure. A more sophisticated compositor
		 * might change an xdg_popup's geometry to ensure it's not positioned
		 * off-screen, for example. */
		wlr_xdg_surface_schedule_configure(popup->xdg_popup->base);
	}
}

static void xdg_popup_destroy(struct wl_listener *listener, void *data) {
	/* Called when the xdg_popup is destroyed. */
	struct xde_popup *popup = wl_container_of(listener, popup, destroy);

	wl_list_remove(&popup->commit.link);
	wl_list_remove(&popup->destroy.link);

	free(popup);
}

static void server_new_xdg_popup(struct wl_listener *listener, void *data) {
	/* This event is raised when a client creates a new popup. */
	struct wlr_xdg_popup *xdg_popup = data;

	struct xde_popup *popup = calloc(1, sizeof(*popup));
	popup->xdg_popup = xdg_popup;

	/* We must add xdg popups to the scene graph so they get rendered. The
	 * wlroots scene graph provides a helper for this, but to use it we must
	 * provide the proper parent scene node of the xdg popup. To enable this,
	 * we always set the user data field of xdg_surfaces to the corresponding
	 * scene node. */
	/* Layer-shell popups get their parent later (layers.c handles them). */
	struct wlr_xdg_surface *parent = xdg_popup->parent ?
		wlr_xdg_surface_try_from_wlr_surface(xdg_popup->parent) : NULL;
	if (parent == NULL || parent->data == NULL) {
		return;
	}
	struct wlr_scene_tree *parent_tree = parent->data;
	xdg_popup->base->data = wlr_scene_xdg_surface_create(parent_tree, xdg_popup->base);

	popup->commit.notify = xdg_popup_commit;
	wl_signal_add(&xdg_popup->base->surface->events.commit, &popup->commit);

	popup->destroy.notify = xdg_popup_destroy;
	wl_signal_add(&xdg_popup->events.destroy, &popup->destroy);
}

static int on_sigterm(int sig, void *data) {
	(void)sig;
	wl_display_terminate(data);
	return 0;
}

/* ---- paste from the clipboard history ---- */

static struct wl_event_source *paste_timer;
static struct wlr_keyboard dummy; /* defined with the test controls below */
static uint32_t keycode_of(struct xkb_keymap *km, xkb_keysym_t want) {
	for (xkb_keycode_t kc = xkb_keymap_min_keycode(km); kc <= xkb_keymap_max_keycode(km); kc++) {
		const xkb_keysym_t *syms;
		int n = xkb_keymap_key_get_syms_by_level(km, kc, 0, 0, &syms);
		for (int i = 0; i < n; i++) if (syms[i] == want) return kc - 8;
	}
	return 0;
}
static int paste_now(void *data) {
	struct xde_server *server = data;
	struct wlr_seat *seat = server->seat;
	struct wlr_keyboard *kb = wlr_seat_get_keyboard(seat);
	if (!seat->keyboard_state.focused_surface || server->locked) return 0;
	uint32_t v = kb && kb->keymap ? keycode_of(kb->keymap, XKB_KEY_v) : 0;
	if (!v && dummy.keymap) { /* no keyboard, or a virtual one with a tiny keymap */
		kb = &dummy;
		wlr_seat_set_keyboard(seat, kb);
		v = keycode_of(kb->keymap, XKB_KEY_v);
	}
	if (!v) return 0;
	/* terminals paste with Ctrl+Shift+V */
	bool term = false;
	if (server->focused && server->focused->xdg_toplevel->app_id) {
		static const char *terms[] = { "foot", "kitty", "Alacritty", "alacritty", "org.kde.konsole",
			"org.wezfurlong.wezterm", "com.mitchellh.ghostty", "org.gnome.Terminal", "xterm", "footclient" };
		for (size_t i = 0; i < sizeof(terms) / sizeof(*terms); i++)
			if (!strcmp(server->focused->xdg_toplevel->app_id, terms[i])) term = true;
	}
	struct wlr_keyboard_modifiers saved = kb->modifiers, m = saved;
	xkb_mod_index_t ctrl = xkb_keymap_mod_get_index(kb->keymap, XKB_MOD_NAME_CTRL);
	xkb_mod_index_t shift = xkb_keymap_mod_get_index(kb->keymap, XKB_MOD_NAME_SHIFT);
	m.depressed |= 1u << ctrl;
	if (term) m.depressed |= 1u << shift;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	uint32_t t = ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
	wlr_seat_keyboard_notify_modifiers(seat, &m);
	wlr_seat_keyboard_notify_key(seat, t, v, WL_KEYBOARD_KEY_STATE_PRESSED);
	wlr_seat_keyboard_notify_key(seat, t + 1, v, WL_KEYBOARD_KEY_STATE_RELEASED);
	wlr_seat_keyboard_notify_modifiers(seat, &saved);
	return 0;
}
void xde_paste_later(struct xde_server *server) {
	if (!paste_timer)
		paste_timer = wl_event_loop_add_timer(wl_display_get_event_loop(server->wl_display), paste_now, server);
	wl_event_source_timer_update(paste_timer, 80);
}

/* ---- Test control: line commands on the fifo named by $XDE_CTL ---- */

static struct xde_toplevel *find_toplevel(struct xde_server *server,
		const char *title) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		const char *tt = tl_title(t);
		if (tt && strcmp(tt, title) == 0) {
			return t;
		}
	}
	return NULL;
}

static uint32_t now_msec(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void add_one_output(struct wlr_backend *backend, void *data) {
	int *wh = data;
	if (wlr_backend_is_headless(backend)) wlr_headless_add_output(backend, wh[0], wh[1]);
}

static void ctl_dump(struct xde_server *server, const char *path) {
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f) {
		return;
	}
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		struct wlr_box *g = tl_geo(t);
		/* frame x y (title bar top left), content w h, flags */
		fprintf(f, "win\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n",
			tl_title(t) ? tl_title(t) : "",
			t->scene_tree->node.x, t->scene_tree->node.y,
			g->width, g->height,
			t == server->focused, t->ssd, t->maximized, t->minimized, t->hover_btn, t->snap, t->ws + 1);
		if (t->title && t->title->buffer) fprintf(f, "titlebuf\t%s\t%d\t%d\t%.2f\n", tl_title(t) ? tl_title(t) : "",
			t->title->buffer->width, t->title->buffer->height, t->drawn_scale);
	}
	fprintf(f, "theme\t%s\n", server->theme.name);
	struct xde_output *go;
	wl_list_for_each(go, &server->outputs, link) {
		struct xde_toplevel *fs = game_fullscreen_on(server, go->wlr_output);
		int hint = fs ? (int)wlr_tearing_control_manager_v1_surface_hint_from_surface(
			server->tearing_mgr, tl_surface(fs)) : -1;
		/* game OUT fullscreen-title hint tearing_now tear_frames tear_rejected vrr_status vrr_failed tear_mode vrr_mode */
		fprintf(f, "game\t%s\t%s\t%d\t%d\t%u\t%u\t%d\t%d\t%d\t%d\n", go->wlr_output->name,
			fs ? (tl_title(fs) ? tl_title(fs) : "?") : "-", hint,
			go->tearing_now, go->tear_frames, go->tear_rejected,
			(int)go->wlr_output->adaptive_sync_status, go->vrr_failed,
			server->tear_mode, server->vrr_mode);
	}
	struct xde_layer *ly;
	wl_list_for_each(ly, &server->layers, link) {
		struct wlr_layer_surface_v1 *ls = ly->layer_surface;
		fprintf(f, "layer\t%s\t%d\t%d\t%d\t%d\t%d\t%d\n", ls->namespace,
			ls->current.layer, ly->scene->tree->node.x, ly->scene->tree->node.y,
			ls->current.actual_width, ls->current.actual_height, ls->surface->mapped);
	}
	struct xde_output *xo;
	wl_list_for_each(xo, &server->outputs, link) {
		fprintf(f, "usable\t%s\t%d\t%d\t%d\t%d\n", xo->wlr_output->name,
			xo->usable.x, xo->usable.y, xo->usable.width, xo->usable.height);
		struct wlr_box ob;
		wlr_output_layout_get_box(server->output_layout, xo->wlr_output, &ob);
		fprintf(f, "output\t%s\t%d\t%d\t%d\t%d\n", xo->wlr_output->name, ob.x, ob.y,
			ob.width, ob.height);
	}
	fprintf(f, "lock\t%d\t%d\n", server->locked, server->lock != NULL);
	fprintf(f, "mouse\t%.2f\t%s\t%d\t%d\t%.2f\t%d\n", server->mouse.speed, server->mouse.flat ? "flat" : "adaptive",
		server->mouse.left_handed, server->mouse.natural, server->mouse.scroll, server->mouse.cursor_size);
	fprintf(f, "cursor\t%.0f\t%.0f\n", server->cursor->x, server->cursor->y);
	fprintf(f, "pointer\t%s\n", server->cursor_name ? server->cursor_name : "-");
	fprintf(f, "ws\t%d\t%d\n", server->ws + 1, server->nws);
	fprintf(f, "idle\t%d\t%d\t%d\t%d\n", server->idle_off / server->idle_unit, server->idle_lock / server->idle_unit,
		server->idle_suspend / server->idle_unit, server->screens_off);
	fprintf(f, "night\t%d\t%d\t%d\n", server->night_on, server->night_temp, server->soft_bright);
	struct xde_output *po;
	wl_list_for_each(po, &server->outputs, link)
		fprintf(f, "power\t%s\t%d\t%.3f\n", po->wlr_output->name, po->wlr_output->enabled, po->wlr_output->scale);
	fprintf(f, "snapzone\t%d\n", server->snap_tree && server->snap_tree->node.enabled ? server->snap_zone : 0);
	fclose(f);
	rename(tmp, path);
}

static struct wlr_keyboard dummy; /* default keyboard, also the test "key" input */

static void ctl_command(struct xde_server *server, char *line) {
	char cmd[32] = {0}, arg[400] = {0};
	double a = 0, b = 0;
	if (sscanf(line, "%31s", cmd) != 1) {
		return;
	}
	const char *rest = line + strlen(cmd);
	while (*rest == ' ') {
		rest++;
	}
	snprintf(arg, sizeof(arg), "%s", rest);

	if (strcmp(cmd, "cursor") == 0 && sscanf(rest, "%lf %lf", &a, &b) == 2) {
		wlr_cursor_warp_closest(server->cursor, NULL, a, b);
		xde_activity(server);
		process_cursor_motion(server, now_msec());
	} else if (strcmp(cmd, "move") == 0 && sscanf(rest, "%lf %lf", &a, &b) == 2) {
		/* like a real mouse: motion, then the frame event clients wait for */
		xde_pointer_move(server, NULL, now_msec(), a, b, a, b);
		server->cursor_frame.notify(&server->cursor_frame, NULL);
	} else if (strcmp(cmd, "press") == 0 || strcmp(cmd, "release") == 0) {
		struct wlr_pointer_button_event ev = {
			.time_msec = now_msec(),
			.button = 0x110 + (uint32_t)atoi(rest),
			.state = cmd[0] == 'p' ? WL_POINTER_BUTTON_STATE_PRESSED
				: WL_POINTER_BUTTON_STATE_RELEASED,
		};
		server->cursor_button.notify(&server->cursor_button, &ev);
		wlr_seat_pointer_notify_frame(server->seat);
	} else if (strcmp(cmd, "key") == 0 && dummy.keymap) {
		/* "key CODE" = evdev press+release through a plain wlr_keyboard, the
		 * same seat path as a physical one (wtype's virtual keymaps do not
		 * reach Xwayland apps) */
		wlr_seat_set_keyboard(server->seat, &dummy);
		uint32_t code = (uint32_t)atoi(rest);
		wlr_seat_keyboard_notify_key(server->seat, now_msec(), code, WL_KEYBOARD_KEY_STATE_PRESSED);
		wlr_seat_keyboard_notify_key(server->seat, now_msec(), code, WL_KEYBOARD_KEY_STATE_RELEASED);
	} else if (strcmp(cmd, "alt") == 0) {
		server->fake_alt = atoi(rest) != 0;
	} else if (strcmp(cmd, "focus") == 0) {
		struct xde_toplevel *t = find_toplevel(server, arg);
		focus_toplevel(t);
	} else if (strcmp(cmd, "close") == 0) {
		struct xde_toplevel *t = find_toplevel(server, arg);
		if (t) {
			tl_send_close(t);
		}
	} else if (strcmp(cmd, "restore") == 0) {
		struct xde_toplevel *t = find_toplevel(server, arg);
		if (t) focus_toplevel(t);
	} else if (strcmp(cmd, "maximize") == 0) {
		struct xde_toplevel *t = find_toplevel(server, arg);
		if (t) xde_toggle_maximize(t);
	} else if (strcmp(cmd, "dump") == 0) {
		ctl_dump(server, arg);
	} else if (strcmp(cmd, "scroll") == 0 && sscanf(rest, "%lf", &a) == 1) {
		wlr_seat_pointer_notify_axis(server->seat, now_msec(), WL_POINTER_AXIS_VERTICAL_SCROLL,
			a, 0, WL_POINTER_AXIS_SOURCE_WHEEL, WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL);
		wlr_seat_pointer_notify_frame(server->seat);
	} else if (strcmp(cmd, "output") == 0) {
		/* hotplug test hooks: "output add 1920x1080", "output del HEADLESS-2" */
		char op[16] = {0}, val[64] = {0};
		sscanf(rest, "%15s %63s", op, val);
		if (!strcmp(op, "add")) {
			int wh[2] = { 1280, 720 };
			sscanf(val, "%dx%d", &wh[0], &wh[1]);
			wlr_multi_for_each_backend(server->backend, add_one_output, wh);
		} else if (!strcmp(op, "del")) {
			struct xde_output *xo, *tmp;
			wl_list_for_each_safe(xo, tmp, &server->outputs, link)
				if (!strcmp(xo->wlr_output->name, val)) { wlr_output_destroy(xo->wlr_output); break; }
		}
	} else if (strcmp(cmd, "ws") == 0) {
		ws_switch(server, atoi(rest) - 1);
	} else if (strcmp(cmd, "quit") == 0) {
		wl_display_terminate(server->wl_display);
	}
}

static int ctl_readable(int fd, uint32_t mask, void *data) {
	struct xde_server *server = data;
	ssize_t n = read(fd, server->ctl_buf + server->ctl_len,
		sizeof(server->ctl_buf) - 1 - server->ctl_len);
	if (n <= 0) {
		return 0;
	}
	server->ctl_len += n;
	server->ctl_buf[server->ctl_len] = 0;
	char *start = server->ctl_buf, *nl;
	while ((nl = strchr(start, '\n'))) {
		*nl = 0;
		ctl_command(server, start);
		start = nl + 1;
	}
	server->ctl_len = strlen(start);
	memmove(server->ctl_buf, start, server->ctl_len + 1);
	if (server->ctl_len >= sizeof(server->ctl_buf) - 1) {
		server->ctl_len = 0;
	}
	return 0;
}

static void add_headless_output(struct wlr_backend *backend, void *data) {
	if (wlr_backend_is_headless(backend)) {
		int w = 1280, h = 720;
		const char *size = getenv("XDE_HEADLESS_SIZE");
		if (size) {
			sscanf(size, "%dx%d", &w, &h);
		}
		int count = 1;
		const char *outs = getenv("XDE_HEADLESS_OUTPUTS");
		if (outs) {
			count = atoi(outs);
		}
		for (int i = 0; i < count; i++) {
			wlr_headless_add_output(backend, w, h);
		}
	}
}


/* Software GL (llvmpipe) costs ~100 MB in the compositor; pixman does the same
 * 2D work in ~17 MB. So GL only where the GPU really renders it; WLR_RENDERER
 * set by the user always wins. */
#include <xf86drm.h>
#include <virtgpu_drm.h>
static bool gpu_has_hw_gl(int fd) {
	if (fd < 0) return false;
	drmVersionPtr v = drmGetVersion(fd);
	if (!v) return true; /* unknown: do not take GL away */
	static const char *hw[] = { "i915", "xe", "amdgpu", "radeon", "nouveau", "nvidia-drm", "msm",
		"panfrost", "panthor", "lima", "v3d", "vc4", "etnaviv", "asahi", "powervr", "tegra", NULL };
	bool ok = false;
	for (int i = 0; hw[i]; i++) if (!strcmp(v->name, hw[i])) ok = true;
	if (!strcmp(v->name, "virtio_gpu")) { /* virgl/venus: host GPU behind it */
		int val = 0;
		struct drm_virtgpu_getparam gp = { .param = VIRTGPU_PARAM_3D_FEATURES, .value = (uintptr_t)&val };
		ok = drmIoctl(fd, DRM_IOCTL_VIRTGPU_GETPARAM, &gp) == 0 && val;
	}
	wlr_log(WLR_INFO, "DRM driver %s: %s renderer", v->name, ok ? "GL" : "pixman");
	drmFreeVersion(v);
	return ok;
}

/* libglvnd loads every EGL vendor it finds; on NVIDIA that drags Mesa in too
 * (libLLVM + gallium, ~28 MB) only for device enumeration. Pin the NVIDIA
 * vendor while our renderer is created; true if we set the variable. */
#define NV_EGL_JSON "/usr/share/glvnd/egl_vendor.d/10_nvidia.json"
static bool pin_nvidia_egl(int fd) {
	if (fd < 0 || getenv("__EGL_VENDOR_LIBRARY_FILENAMES") || access(NV_EGL_JSON, R_OK)) return false;
	drmVersionPtr v = drmGetVersion(fd);
	bool nv = v && !strcmp(v->name, "nvidia-drm");
	if (v) drmFreeVersion(v);
	if (nv) setenv("__EGL_VENDOR_LIBRARY_FILENAMES", NV_EGL_JSON, 1);
	return nv;
}

/* Log: on a real TTY wlroots errors (DRM, HDMI, EDID...) used to land on the
 * console. Now they go to a file, repeats folded into "(repeated N times)"
 * and capped at 4 MB, so the TTY stays clean and the cause can be read later:
 *   session: $XDG_STATE_HOME/xplora-de/xde.log (previous run: xde.log.old)
 *   greeter: /var/cache/xde-greeter/greeter.log */
#define LOG_CAP (4 << 20)
static FILE *log_fp;
static char log_last[512];
static unsigned log_rep;
static long log_size;
static void log_flush_rep(void) {
	if (log_rep && log_fp) log_size += fprintf(log_fp, "    (repeated %u more times)\n", log_rep);
	log_rep = 0;
}
static enum wlr_log_importance log_level = WLR_ERROR;
static void log_cb(enum wlr_log_importance imp, const char *fmt, va_list args) {
	if (imp > log_level) return;
	if (!log_fp) { vfprintf(stderr, fmt, args); fputc('\n', stderr); return; }
	char msg[512];
	vsnprintf(msg, sizeof(msg), fmt, args);
	if (!strcmp(msg, log_last)) { log_rep++; return; }
	log_flush_rep();
	snprintf(log_last, sizeof(log_last), "%s", msg);
	if (log_size > LOG_CAP) return;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	static const char *lv[] = { "", "ERROR", "INFO", "DEBUG" };
	log_size += fprintf(log_fp, "[%5ld.%03ld] %s %s\n", (long)ts.tv_sec, ts.tv_nsec / 1000000L,
		imp < 4 ? lv[imp] : "", msg);
	fflush(log_fp);
}
static void log_open(bool greeter) {
	char dir[512], path[600], old[620];
	if (greeter) snprintf(dir, sizeof(dir), "/var/cache/xde-greeter");
	else {
		const char *st = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
		if (st && *st) snprintf(dir, sizeof(dir), "%s/xplora-de", st);
		else if (home) snprintf(dir, sizeof(dir), "%s/.local/state/xplora-de", home);
		else return;
		char parent[512];
		snprintf(parent, sizeof(parent), "%s", dir);
		for (char *p = parent + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(parent, 0755); *p = '/'; }
		mkdir(dir, 0755);
	}
	snprintf(path, sizeof(path), "%s/%s", dir, greeter ? "greeter.log" : "xde.log");
	snprintf(old, sizeof(old), "%s.old", path);
	rename(path, old);
	FILE *f = fopen(path, "w");
	if (!f) return;
	log_fp = f;
	/* children (bar, apps) inherit this stderr too: their noise leaves the TTY */
	int fd = fileno(f);
	if (isatty(STDERR_FILENO)) dup2(fd, STDERR_FILENO);
	if (isatty(STDOUT_FILENO)) dup2(fd, STDOUT_FILENO);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static void reap_children(int sig) {
	int saved = errno;
	while (waitpid(-1, NULL, WNOHANG) > 0) {}
	errno = saved;
}

int main(int argc, char *argv[]) {
	char *startup_cmd = NULL;
	bool greeter = false;
	for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "-g")) greeter = true;
	/* a file log only when we would write on a real console; tests and
	 * nested runs keep stderr. XDE_LOG=0 turns it off. */
	const char *lg = getenv("XDE_LOG");
	if ((isatty(STDERR_FILENO) && !(lg && !strcmp(lg, "0"))) || (lg && !strcmp(lg, "1"))) log_open(greeter);
	log_level = getenv("XDE_DEBUG") ? WLR_DEBUG : log_fp ? WLR_INFO : WLR_ERROR;
	wlr_log_init(log_level, log_cb);

	int c;
	while ((c = getopt(argc, argv, "s:gh")) != -1) {
		switch (c) {
		case 's':
			startup_cmd = optarg;
			break;
		case 'g':
			greeter = true;
			setenv("XDE_LOCKER", getenv("XDE_GREETER") ? getenv("XDE_GREETER") : "xde-greeter", 1);
			setenv("XDE_BAR", "none", 1);
			break;
		default:
			printf("Usage: %s [-s startup command] [-g (login screen)]\n", argv[0]);
			return 0;
		}
	}
	if (optind < argc) {
		printf("Usage: %s [-s startup command] [-g (login screen)]\n", argv[0]);
		return 0;
	}

	struct xde_server server = {0};
	server.greeter = greeter;
	/* The Wayland display is managed by libwayland. It handles accepting
	 * clients from the Unix socket, managing Wayland globals, and so on. */
	server.wl_display = wl_display_create();
	/* The backend is a wlroots feature which abstracts the underlying input and
	 * output hardware. The autocreate option will choose the most suitable
	 * backend based on the current environment, such as opening an X11 window
	 * if an X11 server is running. */
	/* We add headless outputs ourselves (with XDE_HEADLESS_SIZE), so stop
	 * wlroots from adding its default 1280x720 one. */
	setenv("WLR_HEADLESS_OUTPUTS", "0", 0);
	server.backend = wlr_backend_autocreate(wl_display_get_event_loop(server.wl_display), NULL);
	if (server.backend == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_backend");
		return 1;
	}

	/* Autocreates a renderer, either Pixman, GLES2 or Vulkan for us. The user
	 * can also specify a renderer using the WLR_RENDERER env var.
	 * The renderer is responsible for defining the various pixel formats it
	 * supports for shared memory, this configures that for clients. */
	if (!getenv("WLR_RENDERER") && wlr_backend_get_drm_fd(server.backend) >= 0
			&& !gpu_has_hw_gl(wlr_backend_get_drm_fd(server.backend)))
		setenv("WLR_RENDERER", "pixman", 1);
	bool nv_pinned = pin_nvidia_egl(wlr_backend_get_drm_fd(server.backend));
	server.renderer = wlr_renderer_autocreate(server.backend);
	if (nv_pinned) unsetenv("__EGL_VENDOR_LIBRARY_FILENAMES"); /* apps may use another GPU */
	/* clients (bar, apps) must not inherit our pick */
	if (getenv("WLR_RENDERER")) unsetenv("WLR_RENDERER");
	if (server.renderer == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_renderer");
		return 1;
	}

	wlr_renderer_init_wl_display(server.renderer, server.wl_display);

	/* Autocreates an allocator for us.
	 * The allocator is the bridge between the renderer and the backend. It
	 * handles the buffer creation, allowing wlroots to render onto the
	 * screen */
	server.allocator = wlr_allocator_autocreate(server.backend,
		server.renderer);
	if (server.allocator == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_allocator");
		return 1;
	}

	/* This creates some hands-off wlroots interfaces. The compositor is
	 * necessary for clients to allocate surfaces, the subcompositor allows to
	 * assign the role of subsurfaces to surfaces and the data device manager
	 * handles the clipboard. Each of these wlroots interfaces has room for you
	 * to dig your fingers in and play with their behavior if you want. Note that
	 * the clients cannot set the selection directly without compositor approval,
	 * see the handling of the request_set_selection event below.*/
	server.compositor = wlr_compositor_create(server.wl_display, 6, server.renderer);
	/* Explicit sync: the app says when a frame is ready instead of the driver
	 * guessing. NVIDIA needs it for flicker free GL/Vulkan. Same condition as
	 * sway; WLR_RENDER_NO_EXPLICIT_SYNC=1 turns it off. */
	int sync_fd = wlr_renderer_get_drm_fd(server.renderer);
	if (sync_fd >= 0 && server.renderer->features.timeline && server.backend->features.timeline &&
			wlr_linux_drm_syncobj_manager_v1_create(server.wl_display, 1, sync_fd))
		wlr_log(WLR_INFO, "explicit sync available");
	wlr_subcompositor_create(server.wl_display);
	wlr_viewporter_create(server.wl_display); /* desktop: 1x1 buffers stretched, no per monitor RAM */
	wlr_data_device_manager_create(server.wl_display);
	wlr_primary_selection_v1_device_manager_create(server.wl_display);
	wlr_fractional_scale_manager_v1_create(server.wl_display, 1); /* the scene tells each surface its scale */
	/* clipboard managers (xde-bar's Super+V history, wl-clipboard, cliphist) */
	wlr_data_control_manager_v1_create(server.wl_display);
	wlr_ext_data_control_manager_v1_create(server.wl_display, 1);
	server.screencopy = wlr_screencopy_manager_v1_create(server.wl_display);

	/* Creates an output layout, which a wlroots utility for working with an
	 * arrangement of screens in a physical layout. */
	server.output_layout = wlr_output_layout_create(server.wl_display);
	server.layout_change.notify = layout_change;
	wl_signal_add(&server.output_layout->events.change, &server.layout_change);

	/* Configure a listener to be notified when new outputs are available on the
	 * backend. */
	wl_list_init(&server.outputs);
	server.new_output.notify = server_new_output;
	wl_signal_add(&server.backend->events.new_output, &server.new_output);

	/* Create a scene graph. This is a wlroots abstraction that handles all
	 * rendering and damage tracking. All the compositor author needs to do
	 * is add things that should be rendered to the scene graph at the proper
	 * positions and then call wlr_scene_output_commit() to render a frame if
	 * necessary.
	 */
	server.scene = wlr_scene_create();
	server.scene_layout = wlr_scene_attach_output_layout(server.scene, server.output_layout);
	wlr_xdg_output_manager_v1_create(server.wl_display, server.output_layout);

	/* Set up xdg-shell version 3. The xdg-shell is a Wayland protocol which is
	 * used for application windows. For more detail on shells, refer to
	 * https://drewdevault.com/2018/07/29/Wayland-shells.html.
	 */
	wl_list_init(&server.toplevels);
	wl_list_init(&server.all_toplevels);
	server.deco_mgr = wlr_xdg_decoration_manager_v1_create(server.wl_display);
	server.new_decoration.notify = server_new_decoration;
	wl_signal_add(&server.deco_mgr->events.new_toplevel_decoration, &server.new_decoration);
	/* Desktop background: one flat rect under everything (wallpaper comes later). */
	float bgc[4] = {0, 0, 0, 1};
	server.bg = wlr_scene_rect_create(&server.scene->tree, 16384, 16384, bgc);
	server.wall_tree = wlr_scene_tree_create(&server.scene->tree);
	outputs_init(&server);
	layers_init(&server);
	game_init(&server); /* fullscreen tree goes between top and overlay */
	xwl_init(&server);  /* X menus above windows, below the lock */
	pointer_init(&server);
	lock_init(&server); /* after the layers: its tree is the topmost */
	server.ftl_mgr = wlr_foreign_toplevel_manager_v1_create(server.wl_display);
	server.vkbd_mgr = wlr_virtual_keyboard_manager_v1_create(server.wl_display);
	server.new_vkbd.notify = server_new_vkbd;
	wl_signal_add(&server.vkbd_mgr->events.new_virtual_keyboard, &server.new_vkbd);
	deco_init(&server);
	theme_watch(&server);
	ws_init(&server);
	color_init(&server);
	server.xdg_shell = wlr_xdg_shell_create(server.wl_display, 3);
	server.new_xdg_toplevel.notify = server_new_xdg_toplevel;
	wl_signal_add(&server.xdg_shell->events.new_toplevel, &server.new_xdg_toplevel);
	server.new_xdg_popup.notify = server_new_xdg_popup;
	wl_signal_add(&server.xdg_shell->events.new_popup, &server.new_xdg_popup);

	/*
	 * Creates a cursor, which is a wlroots utility for tracking the cursor
	 * image shown on screen.
	 */
	server.cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(server.cursor, server.output_layout);

	/* Creates an xcursor manager, another wlroots utility which loads up
	 * Xcursor themes to source cursor images from and makes sure that cursor
	 * images are available at all scale factors on the screen (necessary for
	 * HiDPI support). */
	server.cursor_mgr = wlr_xcursor_manager_create(server.mouse.cursor_theme[0] ? server.mouse.cursor_theme : NULL,
		server.mouse.cursor_size ? server.mouse.cursor_size : 24);
	xwl_cursor(&server);

	/*
	 * wlr_cursor *only* displays an image on screen. It does not move around
	 * when the pointer moves. However, we can attach input devices to it, and
	 * it will generate aggregate events for all of them. In these events, we
	 * can choose how we want to process them, forwarding them to clients and
	 * moving the cursor around. More detail on this process is described in
	 * https://drewdevault.com/2018/07/17/Input-handling-in-wlroots.html.
	 *
	 * And more comments are sprinkled throughout the notify functions above.
	 */
	server.cursor_mode = XDE_CURSOR_PASSTHROUGH;
	server.cursor_motion.notify = server_cursor_motion;
	wl_signal_add(&server.cursor->events.motion, &server.cursor_motion);
	server.cursor_motion_absolute.notify = server_cursor_motion_absolute;
	wl_signal_add(&server.cursor->events.motion_absolute,
			&server.cursor_motion_absolute);
	server.cursor_button.notify = server_cursor_button;
	wl_signal_add(&server.cursor->events.button, &server.cursor_button);
	server.cursor_axis.notify = server_cursor_axis;
	wl_signal_add(&server.cursor->events.axis, &server.cursor_axis);
	server.cursor_frame.notify = server_cursor_frame;
	wl_signal_add(&server.cursor->events.frame, &server.cursor_frame);

	/*
	 * Configures a seat, which is a single "seat" at which a user sits and
	 * operates the computer. This conceptually includes up to one keyboard,
	 * pointer, touch, and drawing tablet device. We also rig up a listener to
	 * let us know when new input devices are available on the backend.
	 */
	wl_list_init(&server.keyboards);
	wl_list_init(&server.pointers);
	server.new_input.notify = server_new_input;
	wl_signal_add(&server.backend->events.new_input, &server.new_input);
	server.seat = wlr_seat_create(server.wl_display, "seat0");
	/* There is always a cursor; advertise the pointer even before a mouse shows up
	 * (headless tests, hotplugged mice) so shell clients bind wl_pointer. */
	wlr_seat_set_capabilities(server.seat, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
	/* No keyboard plugged in yet (headless, or before libinput finds one):
	 * still hand clients a real keymap. Xwayland refuses to start without one. */
	if (!wlr_seat_get_keyboard(server.seat)) {
		static const struct wlr_keyboard_impl dummy_impl = { .name = "xde-default-keyboard" };
		wlr_keyboard_init(&dummy, &dummy_impl, "xde-default-keyboard");
		struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
		struct xkb_keymap *km = xkb_keymap_new_from_names(ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
		if (km) wlr_keyboard_set_keymap(&dummy, km);
		xkb_keymap_unref(km);
		xkb_context_unref(ctx);
		wlr_seat_set_keyboard(server.seat, &dummy);
	}
	server.request_cursor.notify = seat_request_cursor;
	wl_signal_add(&server.seat->events.request_set_cursor,
			&server.request_cursor);
	server.pointer_focus_change.notify = seat_pointer_focus_change;
	wl_signal_add(&server.seat->pointer_state.events.focus_change,
			&server.pointer_focus_change);
	server.request_set_selection.notify = seat_request_set_selection;
	wl_signal_add(&server.seat->events.request_set_selection,
			&server.request_set_selection);
	server.request_set_primary.notify = seat_request_set_primary;
	wl_signal_add(&server.seat->events.request_set_primary_selection, &server.request_set_primary);
	server.request_shape.notify = request_shape;
	wl_signal_add(&wlr_cursor_shape_manager_v1_create(server.wl_display, 1)->events.request_set_shape,
		&server.request_shape);
	pointer_seat_init(&server);
	idle_init(&server);

	/* Add a Unix socket to the Wayland display. */
	const char *socket = wl_display_add_socket_auto(server.wl_display);
	if (!socket) {
		wlr_backend_destroy(server.backend);
		return 1;
	}

	/* Start the backend. This will enumerate outputs and inputs, become the DRM
	 * master, etc */
	if (!wlr_backend_start(server.backend)) {
		wlr_backend_destroy(server.backend);
		wl_display_destroy(server.wl_display);
		return 1;
	}

	wlr_multi_for_each_backend(server.backend, add_headless_output, NULL);

	server.ctl_fd = -1;
	const char *ctl_path = getenv("XDE_CTL");
	if (ctl_path) {
		mkfifo(ctl_path, 0600);
		/* O_RDWR keeps the fifo open even when no writer is attached. */
		server.ctl_fd = open(ctl_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (server.ctl_fd >= 0) {
			wl_event_loop_add_fd(wl_display_get_event_loop(server.wl_display),
				server.ctl_fd, WL_EVENT_READABLE, ctl_readable, &server);
		}
	}

	/* Set the WAYLAND_DISPLAY environment variable to our socket and run the
	 * startup command if requested. */
	setenv("WAYLAND_DISPLAY", socket, true);
	/* "Sign out" in the menu sends SIGTERM to this pid */
	char pidbuf[16];
	snprintf(pidbuf, sizeof(pidbuf), "%d", (int)getpid());
	setenv("XDE_PID", pidbuf, true);
	wl_event_loop_add_signal(wl_display_get_event_loop(server.wl_display), SIGTERM, on_sigterm, server.wl_display);
	/* Children are reaped automatically; the shell pieces are separate
	 * processes so a crash there never takes the session down. */
	/* Reap our children with a handler, not SIG_IGN: an ignored SIGCHLD is
	 * inherited across exec (Xwayland then cannot wait for xkbcomp). */
	struct sigaction sa = { .sa_handler = reap_children, .sa_flags = SA_RESTART | SA_NOCLDSTOP };
	sigemptyset(&sa.sa_mask);
	sigaction(SIGCHLD, &sa, NULL);
	if (server.greeter) xde_lock_greeter(&server);
	shell_init(&server);
	if (startup_cmd) {
		if (fork() == 0) {
			xde_child_signals();
			execl("/bin/sh", "/bin/sh", "-c", startup_cmd, (void *)NULL);
		}
	}
	/* Run the Wayland event loop. This does not return until you exit the
	 * compositor. Starting the backend rigged up all of the necessary event
	 * loop configuration to listen to libinput events, DRM events, generate
	 * frame events at the refresh rate, and so on. */
	shotsrv_init(&server, socket);
	wlr_log(WLR_INFO, "Running Wayland compositor on WAYLAND_DISPLAY=%s",
			socket);
	wl_display_run(server.wl_display);


	/* Once wl_display_run returns, we destroy all clients then shut down the
	 * server. */
	shell_finish(&server);
	xwl_finish(&server);
	wl_display_destroy_clients(server.wl_display);

	wl_list_remove(&server.new_decoration.link);
	wl_list_remove(&server.new_layer_surface.link);
	wl_list_remove(&server.new_vkbd.link);
	wl_list_remove(&server.new_xdg_toplevel.link);
	wl_list_remove(&server.new_xdg_popup.link);

	wl_list_remove(&server.cursor_motion.link);
	wl_list_remove(&server.cursor_motion_absolute.link);
	wl_list_remove(&server.cursor_button.link);
	wl_list_remove(&server.cursor_axis.link);
	wl_list_remove(&server.cursor_frame.link);

	wl_list_remove(&server.new_input.link);
	wl_list_remove(&server.request_cursor.link);
	wl_list_remove(&server.pointer_focus_change.link);
	wl_list_remove(&server.request_set_selection.link);
	pointer_finish(&server);
	wl_list_remove(&server.request_set_primary.link);
	wl_list_remove(&server.request_shape.link);
	ws_finish(&server);
	idle_finish(&server);
	color_finish(&server);

	wl_list_remove(&server.new_output.link);
	wl_list_remove(&server.new_lock.link);
	outputs_finish(&server);
	wl_event_source_remove(server.lock_timer);
	if (server.desk_timer) wl_event_source_remove(server.desk_timer);

	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_xcursor_manager_destroy(server.cursor_mgr);
	wl_list_remove(&server.layout_change.link);
	wlr_cursor_destroy(server.cursor);
	wlr_allocator_destroy(server.allocator);
	wlr_renderer_destroy(server.renderer);
	wlr_backend_destroy(server.backend);
	wl_display_destroy(server.wl_display);
	return 0;
}
