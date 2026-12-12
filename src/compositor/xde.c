#include <fcntl.h>
#include <signal.h>
#include "xde.h"

void xde_kb_enter(struct xde_server *server, struct wlr_surface *surface) {
	/* locked: nothing but the lock screen may ever get the keyboard */
	if (server->locked && surface && !xde_lock_surface(surface)) return;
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
		server->focused->xdg_toplevel->base->surface : NULL);
}

static void focus_toplevel(struct xde_toplevel *toplevel) {
	if (toplevel == NULL) {
		return;
	}
	struct xde_server *server = toplevel->server;
	if (server->locked) return;
	struct wlr_seat *seat = server->seat;
	struct xde_toplevel *prev = server->focused;
	if (toplevel->minimized) {
		toplevel->minimized = false;
		if (toplevel->ftl) wlr_foreign_toplevel_handle_v1_set_minimized(toplevel->ftl, false);
		wlr_scene_node_set_enabled(&toplevel->scene_tree->node, true);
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
		wlr_xdg_toplevel_set_activated(prev->xdg_toplevel, false);
		if (prev->ftl) wlr_foreign_toplevel_handle_v1_set_activated(prev->ftl, false);
	}
	server->focused = toplevel;
	if (toplevel->ftl) wlr_foreign_toplevel_handle_v1_set_activated(toplevel->ftl, true);
	wlr_xdg_toplevel_set_activated(toplevel->xdg_toplevel, true);
	if (prev) deco_update(prev);
	deco_update(toplevel);
	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat);
	if (keyboard != NULL) {
		wlr_seat_keyboard_notify_enter(seat, toplevel->xdg_toplevel->base->surface,
			keyboard->keycodes, keyboard->num_keycodes, &keyboard->modifiers);
	}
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

static void spawn(const char *cmd) {
	if (fork() == 0) {
		signal(SIGCHLD, SIG_DFL);
		setsid();
		execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
		_exit(127);
	}
}

static struct wlr_box frame_box(struct xde_toplevel *t);
static int frame_th(struct xde_toplevel *t);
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
	wlr_scene_node_set_position(&t->scene_tree->node, b.x, b.y);
	wlr_xdg_toplevel_set_size(t->xdg_toplevel, b.width, b.height - frame_th(t));
}

/* Win+Left / Win+Right: half of the screen, Win11 snap */
static void snap_to(struct xde_toplevel *t, int side) {
	if (!t->maximized && !t->snap) t->saved = frame_box(t);
	struct wlr_box u = usable_for(t);
	if (t->maximized) {
		t->maximized = false;
		wlr_xdg_toplevel_set_maximized(t->xdg_toplevel, false);
		if (t->ftl) wlr_foreign_toplevel_handle_v1_set_maximized(t->ftl, false);
	}
	t->snap = side;
	int half = u.width / 2;
	place(t, (struct wlr_box){ side == 1 ? u.x : u.x + half, u.y,
		side == 1 ? half : u.width - half, u.height });
	wlr_xdg_toplevel_set_tiled(t->xdg_toplevel, WLR_EDGE_TOP | WLR_EDGE_BOTTOM |
		(side == 1 ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT));
	deco_update(t);
}

static void unsnap(struct xde_toplevel *t) {
	t->snap = 0;
	wlr_xdg_toplevel_set_tiled(t->xdg_toplevel, WLR_EDGE_NONE);
	place(t, t->saved);
	deco_update(t);
}

static void win_shortcut(struct xde_server *server, xkb_keysym_t sym) {
	struct xde_toplevel *t = server->focused;
	if (!t || !t->xdg_toplevel->base->initialized) return;
	if (t->fullscreen && sym != XKB_KEY_Down) return; /* games: no snapping */
	switch (sym) {
	case XKB_KEY_Left:
	case XKB_KEY_Right: {
		int side = sym == XKB_KEY_Left ? 1 : 2;
		/* snapped the other way: back to the floating size, like Windows */
		if (t->snap && t->snap != side) unsnap(t);
		else snap_to(t, side);
		break;
	}
	case XKB_KEY_Up:
		if (!t->maximized) {
			struct wlr_box keep = t->saved;
			bool was_snapped = t->snap != 0;
			if (t->snap) { t->snap = 0; wlr_xdg_toplevel_set_tiled(t->xdg_toplevel, WLR_EDGE_NONE); }
			xde_toggle_maximize(t);
			if (was_snapped) t->saved = keep; /* restore goes to the floating size */
		}
		break;
	case XKB_KEY_Down:
		if (t->maximized) xde_toggle_maximize(t);
		else if (t->snap) unsnap(t);
		else xde_minimize(t);
		break;
	}
}

/* Win+D: hide every window, press again to bring them back */
static void show_desktop(struct xde_server *server) {
	struct xde_toplevel *t;
	bool any = false;
	wl_list_for_each(t, &server->toplevels, link) if (!t->minimized) { any = true; break; }
	/* focusing and minimizing reorder the list: work on a snapshot, oldest first */
	struct xde_toplevel *v[64];
	int n = 0;
	wl_list_for_each_reverse(t, &server->toplevels, link) if (n < 64) v[n++] = t;
	for (int i = 0; i < n; i++) {
		t = v[i];
		if (any && !t->minimized) { t->desk_hidden = true; xde_minimize(t); }
		else if (!any && t->desk_hidden) {
			t->desk_hidden = false;
			t->minimized = false;
			if (t->ftl) wlr_foreign_toplevel_handle_v1_set_minimized(t->ftl, false);
			wlr_scene_node_set_enabled(&t->scene_tree->node, true);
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
		if (server->sw_n < 16) server->sw_list[server->sw_n++] = t;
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
		wlr_scene_node_set_enabled(&t->scene_tree->node, true);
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
	if (server->locked) {
		server->super_tap = false;
		goto pass; /* keyboard focus is only ever a lock surface now */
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
		for (int i = 0; i < nsyms && !handled; i++) {
			xkb_keysym_t k = syms[i];
			/* Volume keys go to the shell (xde-bar control fifo); it owns PipeWire. */
			const char *cmd = k == XKB_KEY_XF86AudioRaiseVolume ? "vol up\n" :
				k == XKB_KEY_XF86AudioLowerVolume ? "vol down\n" :
				k == XKB_KEY_XF86AudioMute ? "mute\n" : NULL;
			if (cmd) { bar_send(cmd); handled = true; continue; }
			if ((mods & WLR_MODIFIER_ALT) && (k == XKB_KEY_Tab || k == XKB_KEY_ISO_Left_Tab)) {
				switcher_start(server, (mods & WLR_MODIFIER_SHIFT) || k == XKB_KEY_ISO_Left_Tab);
				handled = true;
			} else if ((mods & WLR_MODIFIER_ALT) && k == XKB_KEY_F4) {
				if (server->focused) wlr_xdg_toplevel_send_close(server->focused->xdg_toplevel);
				handled = true;
			} else if (mods & WLR_MODIFIER_LOGO) {
				handled = true;
				if (k == XKB_KEY_e || k == XKB_KEY_E) {
					const char *fm = getenv("XDE_FILES");
					spawn(fm && *fm ? fm : "xplora");
				} else if (k == XKB_KEY_d || k == XKB_KEY_D) show_desktop(server);
				else if (k == XKB_KEY_l || k == XKB_KEY_L) xde_lock_now(server);
				else if (k == XKB_KEY_Left || k == XKB_KEY_Right || k == XKB_KEY_Up || k == XKB_KEY_Down)
					win_shortcut(server, k);
				else if (k == XKB_KEY_a || k == XKB_KEY_A) bar_send("qs\n");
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

static void server_new_keyboard(struct xde_server *server,
		struct wlr_input_device *device, bool own_keymap) {
	struct wlr_keyboard *wlr_keyboard = wlr_keyboard_from_input_device(device);

	struct xde_keyboard *keyboard = calloc(1, sizeof(*keyboard));
	keyboard->server = server;
	keyboard->wlr_keyboard = wlr_keyboard;

	/* We need to prepare an XKB keymap and assign it to the keyboard. This
	 * assumes the defaults (e.g. layout = "us"). */
	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, NULL,
		XKB_KEYMAP_COMPILE_NO_FLAGS);

	if (!own_keymap) wlr_keyboard_set_keymap(wlr_keyboard, keymap);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);
	wlr_keyboard_set_repeat_info(wlr_keyboard, 25, 600);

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
}

static void server_new_vkbd(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(listener, server, new_vkbd);
	struct wlr_virtual_keyboard_v1 *vk = data;
	server_new_keyboard(server, &vk->keyboard.base, true);
	/* The focused client must learn the new keymap. */
	if (server->layer_kb) xde_kb_enter(server, server->layer_kb);
	else if (server->focused) xde_kb_enter(server, server->focused->xdg_toplevel->base->surface);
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
		wlr_cursor_set_surface(server->cursor, event->surface,
				event->hotspot_x, event->hotspot_y);
	}
}

static void seat_pointer_focus_change(struct wl_listener *listener, void *data) {
	struct xde_server *server = wl_container_of(
			listener, server, pointer_focus_change);
	/* This event is raised when the pointer focus is changed, including when the
	 * client is closed. We set the cursor image to its default if target surface
	 * is NULL */
	struct wlr_seat_pointer_focus_change_event *event = data;
	if (event->new_surface == NULL) {
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
	}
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

static int frame_th(struct xde_toplevel *t) {
	return xde_has_title(t) ? XDE_TITLE_H : 0;
}

/* Visible frame box in layout coords (title bar included). */
static struct wlr_box frame_box(struct xde_toplevel *t) {
	struct wlr_box *g = &t->xdg_toplevel->base->geometry;
	return (struct wlr_box){ t->scene_tree->node.x, t->scene_tree->node.y,
		g->width, g->height + frame_th(t) };
}

/* Topmost toplevel at a point. *surface is NULL when the point is on our
 * own decoration (title bar or border) rather than on a client surface. */
static struct xde_toplevel *desktop_toplevel_at(
		struct xde_server *server, double lx, double ly,
		struct wlr_surface **surface, double *sx, double *sy) {
	*surface = NULL;
	struct wlr_scene_node *node = wlr_scene_node_at(
		&server->scene->tree.node, lx, ly, sx, sy);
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
 * SSD window (Windows 11 has the same grab area). */
static uint32_t edge_at(struct xde_server *server, double x, double y,
		struct xde_toplevel **out) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		if (t->minimized) continue;
		struct wlr_box b = frame_box(t);
		bool inside = x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height;
		if (inside) return 0; /* a window above covers the point */
		if (!t->ssd || t->maximized || t->fullscreen) continue;
		if (x < b.x - XDE_EDGE || x >= b.x + b.width + XDE_EDGE ||
				y < b.y - XDE_EDGE || y >= b.y + b.height + XDE_EDGE) continue;
		uint32_t e = 0;
		if (x < b.x) e |= WLR_EDGE_LEFT;
		if (x >= b.x + b.width) e |= WLR_EDGE_RIGHT;
		if (y < b.y) e |= WLR_EDGE_TOP;
		if (y >= b.y + b.height) e |= WLR_EDGE_BOTTOM;
		*out = t;
		return e;
	}
	return 0;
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

static void begin_interactive(struct xde_toplevel *toplevel,
		enum xde_cursor_mode mode, uint32_t edges);

static void reset_cursor_mode(struct xde_server *server) {
	/* Reset the cursor mode to passthrough. */
	server->cursor_mode = XDE_CURSOR_PASSTHROUGH;
	server->grabbed_toplevel = NULL;
}

static void process_cursor_move(struct xde_server *server) {
	struct xde_toplevel *toplevel = server->grabbed_toplevel;
	if (toplevel->maximized) {
		/* Like Windows: a maximized window only restores once it is really
		 * dragged, so a plain click or double click on the title stays put. */
		double dx = server->cursor->x - server->press_x, dy = server->cursor->y - server->press_y;
		if (dx * dx + dy * dy < 25) return;
		struct wlr_box fb = frame_box(toplevel);
		double rel = fb.width ? (server->press_x - fb.x) / fb.width : 0.5;
		xde_toggle_maximize(toplevel);
		server->grab_x = rel * toplevel->saved.width;
		server->grab_y = server->press_y - fb.y;
	}
	wlr_scene_node_set_position(&toplevel->scene_tree->node,
		server->cursor->x - server->grab_x,
		server->cursor->y - server->grab_y);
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
	wlr_scene_node_set_position(&toplevel->scene_tree->node, new_left, new_top);
	wlr_xdg_toplevel_set_size(toplevel->xdg_toplevel,
		new_right - new_left, new_bottom - new_top - th);
}

static void process_cursor_motion(struct xde_server *server, uint32_t time) {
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
	struct wlr_surface *surface = NULL;
	struct xde_toplevel *toplevel = desktop_toplevel_at(server,
			server->cursor->x, server->cursor->y, &surface, &sx, &sy);
	struct xde_toplevel *et = NULL;
	uint32_t edges = toplevel ? 0 : edge_at(server, server->cursor->x, server->cursor->y, &et);

	if (toplevel && !surface) {
		struct wlr_box b = frame_box(toplevel);
		int btn = deco_button_at(toplevel, server->cursor->x - b.x, server->cursor->y - b.y);
		set_hover(server, toplevel, btn >= 0 ? btn : XDE_BTN_NONE);
	} else {
		set_hover(server, NULL, XDE_BTN_NONE);
	}
	if (!surface) {
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, edge_cursor(edges));
		wlr_seat_pointer_clear_focus(seat);
		return;
	}
	wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
	wlr_seat_pointer_notify_motion(seat, time, sx, sy);
}

static void server_cursor_motion(struct wl_listener *listener, void *data) {
	struct xde_server *server =
		wl_container_of(listener, server, cursor_motion);
	struct wlr_pointer_motion_event *event = data;
	wlr_cursor_move(server->cursor, &event->pointer->base,
			event->delta_x, event->delta_y);
	process_cursor_motion(server, event->time_msec);
}

static void server_cursor_motion_absolute(
		struct wl_listener *listener, void *data) {
	struct xde_server *server =
		wl_container_of(listener, server, cursor_motion_absolute);
	struct wlr_pointer_motion_absolute_event *event = data;
	wlr_cursor_warp_absolute(server->cursor, &event->pointer->base, event->x,
		event->y);
	process_cursor_motion(server, event->time_msec);
}

static void title_button_action(struct xde_toplevel *t, int btn) {
	switch (btn) {
	case XDE_BTN_CLOSE: wlr_xdg_toplevel_send_close(t->xdg_toplevel); break;
	case XDE_BTN_MAX: xde_toggle_maximize(t); break;
	case XDE_BTN_MIN: xde_minimize(t); break;
	}
}

static void server_cursor_button(struct wl_listener *listener, void *data) {
	struct xde_server *server =
		wl_container_of(listener, server, cursor_button);
	struct wlr_pointer_button_event *event = data;
	bool pressed = event->state == WL_POINTER_BUTTON_STATE_PRESSED;
	double cx = server->cursor->x, cy = server->cursor->y;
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
		reset_cursor_mode(server);
		return;
	}

	double sx, sy;
	struct wlr_surface *surface = NULL;
	struct xde_toplevel *toplevel = desktop_toplevel_at(server, cx, cy, &surface, &sx, &sy);
	if (!toplevel && surface) { /* layer-shell surface (bar, menu...) */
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
	bool alt = (kb && (wlr_keyboard_get_modifiers(kb) & WLR_MODIFIER_ALT)) ||
		server->fake_alt;
	if (alt) {
		if (event->button == 0x110 /* BTN_LEFT */) {
			begin_interactive(toplevel, XDE_CURSOR_MOVE, 0);
		} else if (event->button == 0x111 /* BTN_RIGHT */) {
			begin_interactive(toplevel, XDE_CURSOR_RESIZE,
				WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT);
		}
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
	/* Notify the client with pointer focus of the axis event. */
	wlr_seat_pointer_notify_axis(server->seat,
			event->time_msec, event->orientation, event->delta,
			event->delta_discrete, event->source, event->relative_direction);
}

static void server_cursor_frame(struct wl_listener *listener, void *data) {
	/* This event is forwarded by the cursor when a pointer emits an frame
	 * event. Frame events are sent after regular pointer events to group
	 * multiple events together. For instance, two axis events may happen at the
	 * same time, in which case a frame event won't be sent in between. */
	struct xde_server *server =
		wl_container_of(listener, server, cursor_frame);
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

	wl_list_remove(&output->frame.link);
	wl_list_remove(&output->request_state.link);
	wl_list_remove(&output->destroy.link);
	wl_list_remove(&output->link);
	free(output);
}

/* Monitors came or went (or moved): recompute every usable area and bring
 * windows that ended up outside every monitor onto one, like Windows does. */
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
		wlr_scene_node_set_position(&ft->scene_tree->node, ob.x, ob.y);
		wlr_xdg_toplevel_set_size(ft->xdg_toplevel, ob.width, ob.height);
	}
	struct xde_output *xo;
	wl_list_for_each(xo, &server->outputs, link) {
		struct wlr_box full;
		wlr_output_layout_get_box(server->output_layout, xo->wlr_output, &full);
		if (wlr_box_empty(&full)) continue;
		/* stale usable box from the old position: start over from the full box */
		if (!wlr_box_intersection(&(struct wlr_box){0}, &xo->usable, &full)) xo->usable = full;
		layers_arrange(xo);
	}
	wallpaper_update(server, false);
	outputs_publish(server);
	wlr_cursor_warp_closest(server->cursor, NULL, server->cursor->x, server->cursor->y);
	struct wlr_output *dst = wlr_output_layout_output_at(server->output_layout,
		server->cursor->x, server->cursor->y);
	if (!dst) { xo = wl_container_of(server->outputs.next, xo, link); dst = xo->wlr_output; }
	struct xde_output *dxo = output_for(server, dst);
	struct wlr_box u = dxo && dxo->usable.width > 0 ? dxo->usable : (struct wlr_box){0};
	if (wlr_box_empty(&u)) wlr_output_layout_get_box(server->output_layout, dst, &u);
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		struct wlr_box fb = frame_box(t);
		if (wlr_output_layout_output_at(server->output_layout,
				fb.x + fb.width / 2.0, fb.y + fb.height / 2.0)) continue;
		if (t->maximized) {
			wlr_scene_node_set_position(&t->scene_tree->node, u.x, u.y);
			wlr_xdg_toplevel_set_size(t->xdg_toplevel, u.width, u.height - frame_th(t));
			continue;
		}
		int nx = u.x + (u.width - fb.width) / 2, ny = u.y + (u.height - fb.height) / 2;
		if (nx < u.x) nx = u.x;
		if (ny < u.y) ny = u.y;
		wlr_scene_node_set_position(&t->scene_tree->node, nx, ny); /* node = frame top left */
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
	wlr_output_init_render(wlr_output, server->allocator, server->renderer);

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
	outputs_restore(server, wlr_output, &state, &sx, &sy);

	/* Atomically applies the new output state. */
	wlr_output_commit_state(wlr_output, &state);
	wlr_output_state_finish(&state);

	/* Allocates and configures our state for this output */
	struct xde_output *output = calloc(1, sizeof(*output));
	output->wlr_output = wlr_output;
	output->server = server;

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
	wlr_xdg_toplevel_send_close(t->xdg_toplevel);
}

static void ftl_create(struct xde_toplevel *t) {
	t->ftl = wlr_foreign_toplevel_handle_v1_create(t->server->ftl_mgr);
	if (!t->ftl) return;
	if (t->xdg_toplevel->title) wlr_foreign_toplevel_handle_v1_set_title(t->ftl, t->xdg_toplevel->title);
	if (t->xdg_toplevel->app_id) wlr_foreign_toplevel_handle_v1_set_app_id(t->ftl, t->xdg_toplevel->app_id);
	t->ftl_activate.notify = ftl_activate;
	wl_signal_add(&t->ftl->events.request_activate, &t->ftl_activate);
	t->ftl_minimize.notify = ftl_minimize;
	wl_signal_add(&t->ftl->events.request_minimize, &t->ftl_minimize);
	t->ftl_maximize.notify = ftl_maximize;
	wl_signal_add(&t->ftl->events.request_maximize, &t->ftl_maximize);
	t->ftl_close.notify = ftl_close;
	wl_signal_add(&t->ftl->events.request_close, &t->ftl_close);
	struct xde_output *o;
	wl_list_for_each(o, &t->server->outputs, link) {
		wlr_foreign_toplevel_handle_v1_output_enter(t->ftl, o->wlr_output);
	}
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

static void xdg_toplevel_map(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, map);
	struct xde_server *server = toplevel->server;
	wl_list_insert(&server->toplevels, &toplevel->link);

	/* Place new windows centered on the output under the cursor, cascading
	 * by 32 px so they never stack exactly on top of each other. */
	struct wlr_output *out = wlr_output_layout_output_at(server->output_layout,
		server->cursor->x, server->cursor->y);
	struct wlr_box ob = {0};
	struct xde_output *xo = output_for(server, out);
	if (xo && xo->usable.width > 0) ob = xo->usable;
	else wlr_output_layout_get_box(server->output_layout, out, &ob);
	if (toplevel->fullscreen) goto placed;
	struct wlr_box fb = frame_box(toplevel);
	int off = (server->cascade++ % 6) * 32;
	int x = ob.x + (ob.width - fb.width) / 2 + off - 80;
	int y = ob.y + (ob.height - fb.height) / 2 + off - 80;
	if (x < ob.x) x = ob.x;
	if (y < ob.y) y = ob.y;
	wlr_scene_node_set_position(&toplevel->scene_tree->node, x, y);
placed:
	deco_update(toplevel);
	ftl_create(toplevel);

	focus_toplevel(toplevel);
}

static void focus_next(struct xde_server *server) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		if (!t->minimized) {
			focus_toplevel(t);
			return;
		}
	}
}

static void xdg_toplevel_unmap(struct wl_listener *listener, void *data) {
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

static void xdg_toplevel_commit(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, commit);
	struct wlr_xdg_toplevel *xt = toplevel->xdg_toplevel;

	if (xt->base->initial_commit) {
		/* Ask for server side decorations: Windows 11 style title bars. */
		if (toplevel->decoration) {
			wlr_xdg_toplevel_decoration_v1_set_mode(toplevel->decoration,
				WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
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
	if (t->xdg_toplevel->base->initialized) {
		wlr_xdg_toplevel_decoration_v1_set_mode(t->decoration,
			WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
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
			wlr_xdg_toplevel_decoration_v1_set_mode(deco,
				WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
		}
		return;
	}
}

static void xdg_toplevel_set_title(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, set_title);
	if (t->ftl && t->xdg_toplevel->title)
		wlr_foreign_toplevel_handle_v1_set_title(t->ftl, t->xdg_toplevel->title);
	deco_update(t);
}

static void xdg_toplevel_set_app_id(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, set_app_id);
	if (t->ftl && t->xdg_toplevel->app_id)
		wlr_foreign_toplevel_handle_v1_set_app_id(t->ftl, t->xdg_toplevel->app_id);
}

static void xdg_toplevel_destroy(struct wl_listener *listener, void *data) {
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
	wl_list_remove(&toplevel->set_title.link);
	wl_list_remove(&toplevel->set_app_id.link);
	wlr_scene_node_destroy(&toplevel->scene_tree->node);
	free(toplevel->title_text);
	free(toplevel);
}

static void begin_interactive(struct xde_toplevel *toplevel,
		enum xde_cursor_mode mode, uint32_t edges) {
	struct xde_server *server = toplevel->server;
	double cx = server->cursor->x, cy = server->cursor->y;

	if (toplevel->fullscreen) return;
	if (toplevel->maximized && mode != XDE_CURSOR_MOVE) return;
	server->press_x = cx;
	server->press_y = cy;
	server->grabbed_toplevel = toplevel;
	server->cursor_mode = mode;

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

static void xdg_toplevel_request_move(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, request_move);
	begin_interactive(toplevel, XDE_CURSOR_MOVE, 0);
}

static void xdg_toplevel_request_resize(struct wl_listener *listener, void *data) {
	struct wlr_xdg_toplevel_resize_event *event = data;
	struct xde_toplevel *toplevel = wl_container_of(listener, toplevel, request_resize);
	begin_interactive(toplevel, XDE_CURSOR_RESIZE, event->edges);
}

void xde_toggle_maximize(struct xde_toplevel *t) {
	struct xde_server *server = t->server;
	if (!t->xdg_toplevel->base->initialized || t->fullscreen) return;
	int th = frame_th(t);
	if (!t->maximized) {
		struct wlr_box fb = frame_box(t);
		t->saved = fb;
		struct wlr_output *out = wlr_output_layout_output_at(server->output_layout,
			fb.x + fb.width / 2.0, fb.y + fb.height / 2.0);
		if (!out) out = wlr_output_layout_output_at(server->output_layout,
			server->cursor->x, server->cursor->y);
		struct wlr_box ob = {0};
		struct xde_output *xo = output_for(server, out);
		if (xo && xo->usable.width > 0) ob = xo->usable;
		else wlr_output_layout_get_box(server->output_layout, out, &ob);
		t->maximized = true;
		wlr_scene_node_set_position(&t->scene_tree->node, ob.x, ob.y);
		wlr_xdg_toplevel_set_size(t->xdg_toplevel, ob.width, ob.height - th);
	} else {
		t->maximized = false;
		wlr_scene_node_set_position(&t->scene_tree->node, t->saved.x, t->saved.y);
		wlr_xdg_toplevel_set_size(t->xdg_toplevel, t->saved.width, t->saved.height - th);
	}
	wlr_xdg_toplevel_set_maximized(t->xdg_toplevel, t->maximized);
	if (t->ftl) wlr_foreign_toplevel_handle_v1_set_maximized(t->ftl, t->maximized);
	deco_update(t);
}

/* The usable area changed (bar appeared, resized...): keep maximized windows filling it. */
void xde_refit_maximized(struct xde_output *output) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &output->server->toplevels, link) {
		if (!t->maximized) continue;
		struct wlr_box fb = frame_box(t);
		struct wlr_box ob = {0};
		wlr_output_layout_get_box(output->server->output_layout, output->wlr_output, &ob);
		if (!wlr_box_contains_point(&ob, fb.x + fb.width / 2.0, fb.y + fb.height / 2.0)) continue;
		struct wlr_box u = output->usable;
		wlr_scene_node_set_position(&t->scene_tree->node, u.x, u.y);
		wlr_xdg_toplevel_set_size(t->xdg_toplevel, u.width, u.height - frame_th(t));
	}
}

void xde_minimize(struct xde_toplevel *t) {
	t->minimized = true;
	if (t->ftl) wlr_foreign_toplevel_handle_v1_set_minimized(t->ftl, true);
	wlr_scene_node_set_enabled(&t->scene_tree->node, false);
	if (t->server->focused == t) {
		wlr_xdg_toplevel_set_activated(t->xdg_toplevel, false);
		if (t->ftl) wlr_foreign_toplevel_handle_v1_set_activated(t->ftl, false);
		t->server->focused = NULL;
		focus_next(t->server);
	}
}

static void xdg_toplevel_request_maximize(struct wl_listener *listener, void *data) {
	struct xde_toplevel *t = wl_container_of(listener, t, request_maximize);
	if (!t->xdg_toplevel->base->initialized) return;
	if (t->xdg_toplevel->requested.maximized != t->maximized) {
		xde_toggle_maximize(t);
	} else {
		wlr_xdg_surface_schedule_configure(t->xdg_toplevel->base);
	}
}

static void xdg_toplevel_request_fullscreen(struct wl_listener *listener, void *data) {
	struct xde_toplevel *toplevel =
		wl_container_of(listener, toplevel, request_fullscreen);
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
	wl_list_insert(&server->all_toplevels, &toplevel->all_link);

	toplevel->map.notify = xdg_toplevel_map;
	wl_signal_add(&xdg_toplevel->base->surface->events.map, &toplevel->map);
	toplevel->unmap.notify = xdg_toplevel_unmap;
	wl_signal_add(&xdg_toplevel->base->surface->events.unmap, &toplevel->unmap);
	toplevel->commit.notify = xdg_toplevel_commit;
	wl_signal_add(&xdg_toplevel->base->surface->events.commit, &toplevel->commit);
	toplevel->destroy.notify = xdg_toplevel_destroy;
	wl_signal_add(&xdg_toplevel->events.destroy, &toplevel->destroy);
	toplevel->request_move.notify = xdg_toplevel_request_move;
	wl_signal_add(&xdg_toplevel->events.request_move, &toplevel->request_move);
	toplevel->request_resize.notify = xdg_toplevel_request_resize;
	wl_signal_add(&xdg_toplevel->events.request_resize, &toplevel->request_resize);
	toplevel->request_maximize.notify = xdg_toplevel_request_maximize;
	wl_signal_add(&xdg_toplevel->events.request_maximize, &toplevel->request_maximize);
	toplevel->request_fullscreen.notify = xdg_toplevel_request_fullscreen;
	wl_signal_add(&xdg_toplevel->events.request_fullscreen, &toplevel->request_fullscreen);
	toplevel->set_title.notify = xdg_toplevel_set_title;
	wl_signal_add(&xdg_toplevel->events.set_title, &toplevel->set_title);
	toplevel->set_app_id.notify = xdg_toplevel_set_app_id;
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

/* ---- Test control: line commands on the fifo named by $XDE_CTL ---- */

static struct xde_toplevel *find_toplevel(struct xde_server *server,
		const char *title) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		const char *tt = t->xdg_toplevel->title;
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
		struct wlr_box *g = &t->xdg_toplevel->base->geometry;
		/* frame x y (title bar top left), content w h, flags */
		fprintf(f, "win\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n",
			t->xdg_toplevel->title ? t->xdg_toplevel->title : "",
			t->scene_tree->node.x, t->scene_tree->node.y,
			g->width, g->height,
			t == server->focused, t->ssd, t->maximized, t->minimized, t->hover_btn, t->snap);
	}
	fprintf(f, "theme\t%s\n", server->theme.name);
	struct xde_output *go;
	wl_list_for_each(go, &server->outputs, link) {
		struct xde_toplevel *fs = game_fullscreen_on(server, go->wlr_output);
		int hint = fs ? (int)wlr_tearing_control_manager_v1_surface_hint_from_surface(
			server->tearing_mgr, fs->xdg_toplevel->base->surface) : -1;
		/* game OUT fullscreen-title hint tearing_now tear_frames tear_rejected vrr_status vrr_failed tear_mode vrr_mode */
		fprintf(f, "game\t%s\t%s\t%d\t%d\t%u\t%u\t%d\t%d\t%d\t%d\n", go->wlr_output->name,
			fs ? (fs->xdg_toplevel->title ? fs->xdg_toplevel->title : "?") : "-", hint,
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
	fprintf(f, "cursor\t%.0f\t%.0f\n", server->cursor->x, server->cursor->y);
	fprintf(f, "lock\t%d\t%d\n", server->locked, server->lock != NULL);
	fclose(f);
	rename(tmp, path);
}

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
		process_cursor_motion(server, now_msec());
	} else if (strcmp(cmd, "press") == 0 || strcmp(cmd, "release") == 0) {
		struct wlr_pointer_button_event ev = {
			.time_msec = now_msec(),
			.button = 0x110 + (uint32_t)atoi(rest),
			.state = cmd[0] == 'p' ? WL_POINTER_BUTTON_STATE_PRESSED
				: WL_POINTER_BUTTON_STATE_RELEASED,
		};
		server->cursor_button.notify(&server->cursor_button, &ev);
		wlr_seat_pointer_notify_frame(server->seat);
	} else if (strcmp(cmd, "alt") == 0) {
		server->fake_alt = atoi(rest) != 0;
	} else if (strcmp(cmd, "focus") == 0) {
		struct xde_toplevel *t = find_toplevel(server, arg);
		focus_toplevel(t);
	} else if (strcmp(cmd, "close") == 0) {
		struct xde_toplevel *t = find_toplevel(server, arg);
		if (t) {
			wlr_xdg_toplevel_send_close(t->xdg_toplevel);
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

int main(int argc, char *argv[]) {
	wlr_log_init(getenv("XDE_DEBUG") ? WLR_DEBUG : WLR_ERROR, NULL);
	char *startup_cmd = NULL;

	int c;
	while ((c = getopt(argc, argv, "s:h")) != -1) {
		switch (c) {
		case 's':
			startup_cmd = optarg;
			break;
		default:
			printf("Usage: %s [-s startup command]\n", argv[0]);
			return 0;
		}
	}
	if (optind < argc) {
		printf("Usage: %s [-s startup command]\n", argv[0]);
		return 0;
	}

	struct xde_server server = {0};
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
	server.renderer = wlr_renderer_autocreate(server.backend);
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
	wlr_compositor_create(server.wl_display, 5, server.renderer);
	wlr_subcompositor_create(server.wl_display);
	wlr_data_device_manager_create(server.wl_display);
	wlr_screencopy_manager_v1_create(server.wl_display);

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
	lock_init(&server); /* after the layers: its tree is the topmost */
	server.ftl_mgr = wlr_foreign_toplevel_manager_v1_create(server.wl_display);
	server.vkbd_mgr = wlr_virtual_keyboard_manager_v1_create(server.wl_display);
	server.new_vkbd.notify = server_new_vkbd;
	wl_signal_add(&server.vkbd_mgr->events.new_virtual_keyboard, &server.new_vkbd);
	deco_init(&server);
	theme_watch(&server);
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
	server.cursor_mgr = wlr_xcursor_manager_create(NULL, 24);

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
	server.new_input.notify = server_new_input;
	wl_signal_add(&server.backend->events.new_input, &server.new_input);
	server.seat = wlr_seat_create(server.wl_display, "seat0");
	/* There is always a cursor; advertise the pointer even before a mouse shows up
	 * (headless tests, hotplugged mice) so shell clients bind wl_pointer. */
	wlr_seat_set_capabilities(server.seat, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
	server.request_cursor.notify = seat_request_cursor;
	wl_signal_add(&server.seat->events.request_set_cursor,
			&server.request_cursor);
	server.pointer_focus_change.notify = seat_pointer_focus_change;
	wl_signal_add(&server.seat->pointer_state.events.focus_change,
			&server.pointer_focus_change);
	server.request_set_selection.notify = seat_request_set_selection;
	wl_signal_add(&server.seat->events.request_set_selection,
			&server.request_set_selection);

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
	/* Children are reaped automatically; the shell pieces are separate
	 * processes so a crash there never takes the session down. */
	signal(SIGCHLD, SIG_IGN);
	const char *bar = getenv("XDE_BAR");
	if (!bar) bar = "xde-bar";
	if (*bar && strcmp(bar, "none") != 0 && fork() == 0) {
		signal(SIGCHLD, SIG_DFL); /* SIG_IGN would be inherited by every app */
		execlp(bar, bar, (void *)NULL);
		_exit(127);
	}
	if (startup_cmd) {
		if (fork() == 0) {
			signal(SIGCHLD, SIG_DFL);
			execl("/bin/sh", "/bin/sh", "-c", startup_cmd, (void *)NULL);
		}
	}
	/* Run the Wayland event loop. This does not return until you exit the
	 * compositor. Starting the backend rigged up all of the necessary event
	 * loop configuration to listen to libinput events, DRM events, generate
	 * frame events at the refresh rate, and so on. */
	wlr_log(WLR_INFO, "Running Wayland compositor on WAYLAND_DISPLAY=%s",
			socket);
	wl_display_run(server.wl_display);


	/* Once wl_display_run returns, we destroy all clients then shut down the
	 * server. */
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

	wl_list_remove(&server.new_output.link);
	wl_list_remove(&server.new_lock.link);
	outputs_finish(&server);
	wl_event_source_remove(server.lock_timer);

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
