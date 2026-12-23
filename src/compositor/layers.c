/* wlr-layer-shell: bar, start menu, notifications, OSDs live here.
 * Exclusive zones shrink each output's usable box, which maximize uses. */
#include "xde.h"
#include <math.h>
#include <wlr/types/wlr_fractional_scale_v1.h>

void xde_surface_scale(struct wlr_surface *s, struct wlr_output *o) {
	if (!o || o->scale <= 1) return;
	wlr_fractional_scale_v1_notify_scale(s, o->scale);
	wlr_surface_set_preferred_buffer_scale(s, (int)ceilf(o->scale));
}

struct xde_output *output_for(struct xde_server *server, struct wlr_output *wo) {
	struct xde_output *o;
	wl_list_for_each(o, &server->outputs, link) {
		if (o->wlr_output == wo) return o;
	}
	return NULL;
}

void layers_arrange(struct xde_output *output) {
	struct xde_server *server = output->server;
	struct wlr_box full = {0};
	wlr_output_layout_get_box(server->output_layout, output->wlr_output, &full);
	struct wlr_box usable = full;
	/* exclusive surfaces first (overlay to background), then the rest */
	for (int pass = 0; pass < 2; pass++) {
		for (int l = 3; l >= 0; l--) {
			struct xde_layer *ly;
			wl_list_for_each(ly, &server->layers, link) {
				struct wlr_layer_surface_v1 *ls = ly->layer_surface;
				if (ls->output != output->wlr_output || !ls->initialized) continue;
				if ((int)ls->current.layer != l) continue;
				bool excl = ls->current.exclusive_zone > 0;
				if ((pass == 0) != excl) continue;
				wlr_scene_layer_surface_v1_configure(ly->scene, &full, &usable);
			}
		}
	}
	bool changed = memcmp(&usable, &output->usable, sizeof(usable)) != 0;
	output->usable = usable;
	if (changed && !server->out_applying) xde_refit_maximized(output);
}

static void layer_kb_drop(struct xde_layer *ly) {
	struct xde_server *server = ly->server;
	struct wlr_surface *s = ly->layer_surface->surface;
	bool had = server->layer_kb == s || server->layer_excl == s;
	if (server->layer_excl == s) server->layer_excl = NULL;
	if (had) xde_kb_restore(server);
}

static void layer_map(struct wl_listener *l, void *data) {
	struct xde_layer *ly = wl_container_of(l, ly, map);
	struct wlr_layer_surface_v1 *ls = ly->layer_surface;
	struct xde_output *o = output_for(ly->server, ls->output);
	if (o) layers_arrange(o);
	/* Menus and launchers on top/overlay that want the keyboard get it on map. */
	if (ls->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE &&
			ls->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP) {
		if (ls->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)
			ly->server->layer_excl = ls->surface;
		ly->server->layer_kb = ls->surface;
		xde_kb_enter(ly->server, ls->surface);
	}
}

static void layer_unmap(struct wl_listener *l, void *data) {
	struct xde_layer *ly = wl_container_of(l, ly, unmap);
	if (ly->server->desktop_kb == ly->layer_surface->surface) ly->server->desktop_kb = NULL;
	layer_kb_drop(ly);
	struct xde_output *o = output_for(ly->server, ly->layer_surface->output);
	if (o) layers_arrange(o);
}

static void layer_commit(struct wl_listener *l, void *data) {
	struct xde_layer *ly = wl_container_of(l, ly, commit);
	struct wlr_layer_surface_v1 *ls = ly->layer_surface;
	if (!ls->output) return;
	/* move between layer trees when the client changes its layer */
	struct wlr_scene_tree *want = ly->server->layer_tree[ls->current.layer];
	if (ly->scene->tree->node.parent != want) {
		wlr_scene_node_reparent(&ly->scene->tree->node, want);
	}
	if (ls->initial_commit || ls->current.committed) {
		struct xde_output *o = output_for(ly->server, ls->output);
		if (o) layers_arrange(o);
	}
}

static void layer_destroy(struct wl_listener *l, void *data) {
	struct xde_layer *ly = wl_container_of(l, ly, destroy);
	if (ly->server->desktop_kb == ly->layer_surface->surface) ly->server->desktop_kb = NULL;
	layer_kb_drop(ly);
	wl_list_remove(&ly->link);
	wl_list_remove(&ly->map.link);
	wl_list_remove(&ly->unmap.link);
	wl_list_remove(&ly->commit.link);
	wl_list_remove(&ly->destroy.link);
	wl_list_remove(&ly->new_popup.link);
	free(ly);
}


struct layer_popup { struct wlr_xdg_popup *p; struct wl_listener commit, destroy; };

static void lpopup_commit(struct wl_listener *l, void *data) {
	struct layer_popup *p = wl_container_of(l, p, commit);
	if (p->p->base->initial_commit) wlr_xdg_surface_schedule_configure(p->p->base);
}

static void lpopup_destroy(struct wl_listener *l, void *data) {
	struct layer_popup *p = wl_container_of(l, p, destroy);
	wl_list_remove(&p->commit.link);
	wl_list_remove(&p->destroy.link);
	free(p);
}

static void layer_new_popup(struct wl_listener *l, void *data) {
	struct xde_layer *ly = wl_container_of(l, ly, new_popup);
	struct wlr_xdg_popup *popup = data;
	struct layer_popup *p = calloc(1, sizeof(*p));
	p->p = popup;
	popup->base->data = wlr_scene_xdg_surface_create(ly->scene->tree, popup->base);
	p->commit.notify = lpopup_commit;
	wl_signal_add(&popup->base->surface->events.commit, &p->commit);
	p->destroy.notify = lpopup_destroy;
	wl_signal_add(&popup->events.destroy, &p->destroy);
}

static void new_layer_surface(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, new_layer_surface);
	struct wlr_layer_surface_v1 *ls = data;
	if (!ls->output) {
		struct wlr_output *o = wlr_output_layout_output_at(server->output_layout,
			server->cursor->x, server->cursor->y);
		if (!o && !wl_list_empty(&server->outputs)) {
			struct xde_output *first = wl_container_of(server->outputs.next, first, link);
			o = first->wlr_output;
		}
		if (!o) {
			wlr_layer_surface_v1_destroy(ls);
			return;
		}
		ls->output = o;
	}
	xde_surface_scale(ls->surface, ls->output);
	struct xde_layer *ly = calloc(1, sizeof(*ly));
	ly->server = server;
	ly->layer_surface = ls;
	ly->scene = wlr_scene_layer_surface_v1_create(
		server->layer_tree[ls->pending.layer], ls);
	ls->data = ly->scene->tree;
	wl_list_insert(&server->layers, &ly->link);
	ly->map.notify = layer_map;
	wl_signal_add(&ls->surface->events.map, &ly->map);
	ly->unmap.notify = layer_unmap;
	wl_signal_add(&ls->surface->events.unmap, &ly->unmap);
	ly->commit.notify = layer_commit;
	wl_signal_add(&ls->surface->events.commit, &ly->commit);
	ly->destroy.notify = layer_destroy;
	wl_signal_add(&ls->events.destroy, &ly->destroy);
	ly->new_popup.notify = layer_new_popup;
	wl_signal_add(&ls->events.new_popup, &ly->new_popup);
}

void layers_init(struct xde_server *server) {
	wl_list_init(&server->layers);
	struct wlr_scene_tree *root = &server->scene->tree;
	server->layer_tree[0] = wlr_scene_tree_create(root); /* background */
	server->layer_tree[1] = wlr_scene_tree_create(root); /* bottom */
	server->windows = wlr_scene_tree_create(root);
	server->layer_tree[2] = wlr_scene_tree_create(root); /* top */
	server->layer_tree[3] = wlr_scene_tree_create(root); /* overlay */
	server->layer_shell = wlr_layer_shell_v1_create(server->wl_display, 4);
	server->new_layer_surface.notify = new_layer_surface;
	wl_signal_add(&server->layer_shell->events.new_surface, &server->new_layer_surface);
}
