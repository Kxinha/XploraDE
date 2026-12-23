/* Virtual desktops of the taskbar pager: ext-workspace-v1 client. */
#define _GNU_SOURCE
#include <stdlib.h>
#include "shell.h"
#include "ext-workspace-v1-client-protocol.h"

#define MAXDESK 9
static struct ext_workspace_manager_v1 *mgr;
static struct desk { struct ext_workspace_handle_v1 *h; bool active, pending; } desks[MAXDESK];
static int n;
static bool changed;

int desks_n(void) { return n; }
int desks_current(void) {
	for (int i = 0; i < n; i++) if (desks[i].active) return i;
	return 0;
}
void desks_go(int i) {
	if (i < 0 || i >= n) return;
	ext_workspace_handle_v1_activate(desks[i].h);
	ext_workspace_manager_v1_commit(mgr);
}

static void w_str(void *d, struct ext_workspace_handle_v1 *h, const char *s) {}
static void w_coord(void *d, struct ext_workspace_handle_v1 *h, struct wl_array *a) {}
static void w_state(void *d, struct ext_workspace_handle_v1 *h, uint32_t st) {
	for (int i = 0; i < n; i++) if (desks[i].h == h) {
		desks[i].pending = st & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE;
		changed = true;
	}
}
static void w_caps(void *d, struct ext_workspace_handle_v1 *h, uint32_t c) {}
static void w_removed(void *d, struct ext_workspace_handle_v1 *h) {
	for (int i = 0; i < n; i++) if (desks[i].h == h) {
		for (n--; i < n; i++) desks[i] = desks[i + 1];
		changed = true;
	}
	ext_workspace_handle_v1_destroy(h);
}
static const struct ext_workspace_handle_v1_listener w_listener = {
	.id = w_str, .name = w_str, .coordinates = w_coord, .state = w_state, .capabilities = w_caps, .removed = w_removed,
};

static void g_caps(void *d, struct ext_workspace_group_handle_v1 *g, uint32_t c) {}
static void g_out(void *d, struct ext_workspace_group_handle_v1 *g, struct wl_output *o) {}
static void g_ws(void *d, struct ext_workspace_group_handle_v1 *g, struct ext_workspace_handle_v1 *w) {}
static void g_removed(void *d, struct ext_workspace_group_handle_v1 *g) { ext_workspace_group_handle_v1_destroy(g); }
static const struct ext_workspace_group_handle_v1_listener g_listener = {
	.capabilities = g_caps, .output_enter = g_out, .output_leave = g_out,
	.workspace_enter = g_ws, .workspace_leave = g_ws, .removed = g_removed,
};

static void m_group(void *d, struct ext_workspace_manager_v1 *m, struct ext_workspace_group_handle_v1 *g) {
	ext_workspace_group_handle_v1_add_listener(g, &g_listener, NULL);
}
static void m_ws(void *d, struct ext_workspace_manager_v1 *m, struct ext_workspace_handle_v1 *w) {
	ext_workspace_handle_v1_add_listener(w, &w_listener, NULL);
	if (n < MAXDESK) desks[n++] = (struct desk){ .h = w };
	changed = true;
}
static void m_done(void *d, struct ext_workspace_manager_v1 *m) {
	if (!changed) return;
	changed = false;
	for (int i = 0; i < n; i++) desks[i].active = desks[i].pending;
	draw_bar();
}
static void m_finished(void *d, struct ext_workspace_manager_v1 *m) {
	ext_workspace_manager_v1_destroy(m);
	mgr = NULL;
	n = 0;
}
static const struct ext_workspace_manager_v1_listener m_listener = {
	.workspace_group = m_group, .workspace = m_ws, .done = m_done, .finished = m_finished,
};
void desks_bind(struct wl_registry *r, uint32_t name) {
	mgr = wl_registry_bind(r, name, &ext_workspace_manager_v1_interface, 1);
	ext_workspace_manager_v1_add_listener(mgr, &m_listener, NULL);
}
