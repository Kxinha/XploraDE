/* Virtual desktops. One set for all monitors, like Windows. A window lives on
 * one desktop; windows of the others have their scene node disabled, so they
 * cost nothing to draw. Bars learn about it with standard protocols:
 * ext-workspace-v1 lists the desktops, and a window that is on another desktop
 * leaves every output in wlr-foreign-toplevel-management. */
#include "xde.h"
#include <wlr/types/wlr_ext_workspace_v1.h>

/* the scene node follows both reasons a window can be hidden */
void ws_show(struct xde_toplevel *t) {
	wlr_scene_node_set_enabled(&t->scene_tree->node, !t->minimized && t->ws == t->server->ws);
}

void ws_ftl(struct xde_toplevel *t) {
	if (!t->ftl) return;
	struct xde_output *o;
	wl_list_for_each(o, &t->server->outputs, link) {
		if (t->ws == t->server->ws) wlr_foreign_toplevel_handle_v1_output_enter(t->ftl, o->wlr_output);
		else wlr_foreign_toplevel_handle_v1_output_leave(t->ftl, o->wlr_output);
	}
}

/* screens came or went */
void ws_outputs(struct xde_server *server) {
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) ws_ftl(t);
	struct xde_output *o;
	if (server->ws_group) wl_list_for_each(o, &server->outputs, link)
		wlr_ext_workspace_group_handle_v1_output_enter(server->ws_group, o->wlr_output);
}

void ws_switch(struct xde_server *server, int n) {
	if (n < 0 || n >= server->nws || n == server->ws || server->locked) return;
	int was = server->ws;
	server->ws = n;
	/* a window being dragged comes along */
	if (server->grabbed_toplevel) server->grabbed_toplevel->ws = n;
	struct xde_toplevel *t, *top = NULL;
	wl_list_for_each(t, &server->toplevels, link) {
		if (t->ws != n && t->ws != was) continue;
		ws_show(t);
		ws_ftl(t);
		if (t->fullscreen && t->fs_output) wlr_output_schedule_frame(t->fs_output);
		if (!top && t->ws == n && !t->minimized) top = t; /* most recent first */
	}
	if (server->ws_handle[was]) wlr_ext_workspace_handle_v1_set_active(server->ws_handle[was], false);
	if (server->ws_handle[n]) wlr_ext_workspace_handle_v1_set_active(server->ws_handle[n], true);
	if (top) xde_focus(top);
	else xde_focus_none(server);
	idle_inhibit_update(server);
	xde_pointer_refresh(server);
}

void ws_move(struct xde_toplevel *t, int n) {
	struct xde_server *server = t->server;
	if (n < 0 || n >= server->nws || n == t->ws) return;
	/* dialogs go with their window */
	struct xde_toplevel *o;
	wl_list_for_each(o, &server->toplevels, link)
		if (o == t || (o->xdg_toplevel && t->xdg_toplevel && o->xdg_toplevel->parent == t->xdg_toplevel) ||
				(o->xw && t->xw && o->xw->parent == t->xw)) {
			o->ws = n;
			ws_show(o);
			ws_ftl(o);
		}
	if (server->focused && server->focused->ws != server->ws) xde_focus_next(server);
	xde_pointer_refresh(server);
}

/* Win+Ctrl+arrows: d is -1 or 1; carry takes the active window along */
void ws_step(struct xde_server *server, int d, bool carry) {
	int n = server->ws + d;
	if (n < 0 || n >= server->nws) return;
	struct xde_toplevel *t = carry ? server->focused : NULL;
	if (t) ws_move(t, n);
	ws_switch(server, n);
	if (t) xde_focus(t);
}

static void ws_commit(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, ws_commit);
	struct wlr_ext_workspace_v1_commit_event *ev = data;
	struct wlr_ext_workspace_v1_request *r;
	wl_list_for_each(r, ev->requests, link) {
		if (r->type != WLR_EXT_WORKSPACE_V1_REQUEST_ACTIVATE) continue;
		for (int i = 0; i < server->nws; i++)
			if (server->ws_handle[i] && r->activate.workspace == server->ws_handle[i]) { ws_switch(server, i); break; }
	}
}

/* xde.conf "workspaces" = 1..9 */
void ws_config(struct xde_server *server) {
	char v[16];
	themefile_conf_get(server->config_path, "workspaces", v, sizeof(v), "4");
	int n = atoi(v);
	if (n < 1) n = 1;
	if (n > XDE_MAXWS) n = XDE_MAXWS;
	if (n == server->nws) return;
	if (server->ws >= n) { /* the current desktop goes away */
		server->nws = server->nws > n ? server->nws : n;
		ws_switch(server, n - 1);
		if (server->ws >= n) return; /* locked: next reload */
	}
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) if (t->ws >= n) { t->ws = n - 1; ws_show(t); ws_ftl(t); }
	server->nws = n;
	for (int i = 0; i < XDE_MAXWS; i++) {
		if (i >= n && server->ws_handle[i]) {
			wlr_ext_workspace_handle_v1_destroy(server->ws_handle[i]);
			server->ws_handle[i] = NULL;
		} else if (i < n && !server->ws_handle[i]) {
			char id[8], name[24];
			snprintf(id, sizeof(id), "%d", i + 1);
			snprintf(name, sizeof(name), "Desktop %d", i + 1);
			struct wlr_ext_workspace_handle_v1 *h = wlr_ext_workspace_handle_v1_create(server->ws_mgr, id,
				EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE);
			if (!h) continue;
			server->ws_handle[i] = h;
			wlr_ext_workspace_handle_v1_set_name(h, name);
			wlr_ext_workspace_handle_v1_set_coordinates(h, &(uint32_t){ i }, 1);
			wlr_ext_workspace_handle_v1_set_group(h, server->ws_group);
			wlr_ext_workspace_handle_v1_set_active(h, i == server->ws);
		}
	}
}

void ws_init(struct xde_server *server) {
	server->ws_mgr = wlr_ext_workspace_manager_v1_create(server->wl_display, 1);
	server->ws_group = wlr_ext_workspace_group_handle_v1_create(server->ws_mgr, 0);
	server->ws_commit.notify = ws_commit;
	wl_signal_add(&server->ws_mgr->events.commit, &server->ws_commit);
	ws_config(server);
}
void ws_finish(struct xde_server *server) { wl_list_remove(&server->ws_commit.link); }
