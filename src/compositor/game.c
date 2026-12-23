/* Games: real fullscreen, tearing (wp_tearing_control_v1) and VRR.
 *
 * xde.conf keys
 *   tearing = on | off        on: a fullscreen window that sets the async
 *                             presentation hint gets tearing page flips
 *   vrr = fullscreen | always | off
 *
 * Every output frame goes through game_output_frame. With nothing special
 * going on it is the same as wlr_scene_output_commit. Tearing is only asked
 * for when the fullscreen client hints async, and the state is tested first
 * so a backend that cannot tear (or the NVIDIA driver refusing it) falls back
 * to a normal vsynced flip instead of dropping the frame. */
#include "xde.h"
#include <time.h>

void game_init(struct xde_server *server) {
	server->tearing_mgr = wlr_tearing_control_manager_v1_create(server->wl_display, 1);
	server->fs_tree = wlr_scene_tree_create(&server->scene->tree);
	/* sit right above the top layer, under overlay (OSDs, notifications) */
	wlr_scene_node_place_below(&server->fs_tree->node, &server->layer_tree[3]->node);
	game_config(server);
}

void game_config(struct xde_server *server) {
	char v[32];
	themefile_conf_get(server->config_path, "tearing", v, sizeof(v), "on");
	server->tear_mode = strcmp(v, "off") != 0;
	themefile_conf_get(server->config_path, "vrr", v, sizeof(v), "fullscreen");
	server->vrr_mode = !strcmp(v, "off") ? 0 : !strcmp(v, "always") ? 2 : 1;
	struct xde_output *o;
	wl_list_for_each(o, &server->outputs, link) {
		o->vrr_failed = false;
		wlr_output_schedule_frame(o->wlr_output);
	}
}

struct xde_toplevel *game_fullscreen_on(struct xde_server *server, struct wlr_output *out) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) /* front to back */
		if (t->fullscreen && t->fs_output == out && !t->minimized && t->ws == server->ws &&
				tl_surface(t)->mapped)
			return t;
	return NULL;
}

void xde_set_fullscreen(struct xde_toplevel *t, bool on, struct wlr_output *out) {
	struct xde_server *server = t->server;
	if (!tl_ready(t)) return;
	if (on == t->fullscreen) {
		tl_schedule(t);
		return;
	}
	if (on) {
		struct wlr_box *g = tl_geo(t);
		t->fs_saved = (struct wlr_box){ t->scene_tree->node.x, t->scene_tree->node.y,
			g->width, g->height + (t->ssd ? XDE_TITLE_H : 0) };
		/* the app did not name a screen: the main display, unless the user
		 * dragged the window to another one (a video on the side screen) */
		bool mapped = tl_surface(t) && tl_surface(t)->mapped;
		if (!out && (!mapped || !t->user_moved)) out = xde_primary_output(server);
		if (!out) out = wlr_output_layout_output_at(server->output_layout,
			t->fs_saved.x + t->fs_saved.width / 2.0, t->fs_saved.y + t->fs_saved.height / 2.0);
		if (!out) out = wlr_output_layout_output_at(server->output_layout,
			server->cursor->x, server->cursor->y);
		if (!out) return;
		struct wlr_box ob;
		wlr_output_layout_get_box(server->output_layout, out, &ob);
		t->fullscreen = true;
		t->fs_output = out;
		wlr_scene_node_reparent(&t->scene_tree->node, server->fs_tree);
		tl_move(t, ob.x, ob.y);
		tl_set_size(t, ob.width, ob.height);
	} else {
		t->fullscreen = false;
		struct wlr_output *was = t->fs_output;
		t->fs_output = NULL;
		wlr_scene_node_reparent(&t->scene_tree->node, server->windows);
		if (t->maximized) {
			struct xde_output *xo;
			wl_list_for_each(xo, &server->outputs, link)
				if (xo->wlr_output == was) {
					tl_move(t, xo->usable.x, xo->usable.y);
					tl_set_size(t, xo->usable.width,
						xo->usable.height - (t->ssd ? XDE_TITLE_H : 0));
				}
		} else if (t->fs_saved.width <= 0) { /* went fullscreen before mapping */
			struct wlr_box ob = {0};
			if (was) wlr_output_layout_get_box(server->output_layout, was, &ob);
			tl_move(t, ob.x + ob.width / 4, ob.y + ob.height / 4);
			tl_set_size(t, 0, 0);
		} else {
			tl_move(t, t->fs_saved.x, t->fs_saved.y);
			tl_set_size(t, t->fs_saved.width,
				t->fs_saved.height - (t->ssd ? XDE_TITLE_H : 0));
		}
		if (was) wlr_output_schedule_frame(was);
	}
	idle_inhibit_update(server);
	tl_set_fullscreen(t, t->fullscreen);
	if (t->ftl) wlr_foreign_toplevel_handle_v1_set_fullscreen(t->ftl, t->fullscreen);
	t->title_w = -1;
	deco_update(t);
}

/* When the graphics card cannot show the mouse pointer by itself, wlroots paints it
 * into the frame, and a screen capture is a copy of the frame. So the pointer has to
 * stay out of the one frame a screenshot takes. True when there was one to hide. */
static void damage_all(struct wlr_output *wo) {
	pixman_region32_t all;
	pixman_region32_init_rect(&all, 0, 0, wo->width, wo->height);
	struct wlr_output_event_damage ev = { .output = wo, .damage = &all };
	wl_signal_emit_mutable(&wo->events.damage, &ev);
	pixman_region32_fini(&all);
}
bool pointer_hide(struct xde_output *o) {
	struct wlr_output *wo = o->wlr_output;
	struct wlr_output_cursor *c;
	int n = 0;
	wl_list_for_each(c, &wo->cursors, link) {
		if (n == 4 || !c->enabled || !c->visible || wo->hardware_cursor == c) continue;
		c->enabled = false;
		o->hidden[n++] = c;
	}
	if (n) damage_all(wo);
	return n > 0;
}
void pointer_unhide(struct xde_output *o) {
	for (int i = 0; i < 4; i++) {
		if (o->hidden[i]) o->hidden[i]->enabled = true;
		o->hidden[i] = NULL;
	}
	damage_all(o->wlr_output);
}

/* Does a capture that asked for no pointer wait for this frame? Screenshots only:
 * a recording asks for every frame, and hiding it there would hide it for good. */
static bool bare_capture(struct xde_output *o) {
	struct wlr_screencopy_frame_v1 *f;
	wl_list_for_each(f, &o->server->screencopy->frames, link) {
		if (f->output != o->wlr_output || !f->buffer || f->overlay_cursor) continue;
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		int64_t now = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, last = o->bare_at;
		o->bare_at = now;
		return !last || now - last > 500;
	}
	return false;
}

void game_output_frame(struct xde_output *output) {
	struct xde_server *server = output->server;
	struct wlr_output *wo = output->wlr_output;
	struct wlr_scene_output *so = wlr_scene_get_scene_output(server->scene, wo);
	if (!so || !wo->enabled || !wlr_output_layout_get(server->output_layout, wo)) return;

	if (output->color_dirty && color_apply(output)) { /* that commit used this frame */
		wlr_output_schedule_frame(wo);
		return;
	}
	struct xde_toplevel *fs = server->locked ? NULL : game_fullscreen_on(server, wo);
	bool want_vrr = !output->vrr_failed &&
		(server->vrr_mode == 2 || (server->vrr_mode == 1 && fs));
	bool vrr_on = wo->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
	bool vrr_change = want_vrr != vrr_on && (wo->adaptive_sync_supported || !want_vrr);
	if (want_vrr && !wo->adaptive_sync_supported) output->vrr_failed = true;

	bool tear = fs && server->tear_mode &&
		wlr_tearing_control_manager_v1_surface_hint_from_surface(server->tearing_mgr,
			tl_surface(fs)) == WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC;

	bool hidden = bare_capture(output) && pointer_hide(output);
	if (!vrr_change && !wlr_scene_output_needs_frame(so)) goto done;

	struct wlr_output_state st;
	wlr_output_state_init(&st);
	if (!(output->copy ? output_copy_frame(output, so, &st) :
			wlr_scene_output_build_state(so, &st, NULL))) {
		wlr_output_state_finish(&st);
		goto done;
	}
	if (vrr_change) wlr_output_state_set_adaptive_sync_enabled(&st, want_vrr);
	if (tear) {
		st.tearing_page_flip = true;
		if (!wlr_output_test_state(wo, &st)) {
			st.tearing_page_flip = false;
			output->tear_rejected++;
			tear = false;
		}
	}
	bool ok = wlr_output_commit_state(wo, &st);
	if (!ok && vrr_change && want_vrr) {
		/* VRR refused: remember and commit the frame without it */
		output->vrr_failed = true;
		st.committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
		ok = wlr_output_commit_state(wo, &st);
	}
	if (!ok && st.tearing_page_flip) {
		st.tearing_page_flip = false;
		output->tear_rejected++;
		tear = false;
		ok = wlr_output_commit_state(wo, &st);
	}
	if (ok && tear) output->tear_frames++;
	output->tearing_now = ok && tear;
	wlr_output_state_finish(&st);
done:
	if (hidden) pointer_unhide(output);
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(so, &now);
}
