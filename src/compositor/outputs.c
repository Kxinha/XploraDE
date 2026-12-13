/* Monitor setup over wlr-output-management-unstable-v1 (what Settings > Tela
 * and tools like wlr-randr/kanshi speak). Applied setups are saved to
 * $XDG_CONFIG_HOME/xplora-de/outputs.conf and restored when the output shows
 * up again: "NAME WIDTH HEIGHT REFRESH_MHZ SCALE X Y ON TRANSFORM" (last two optional).
 * A monitor saved as off stays off, unless it is the only screen there is. */
#include "xde.h"

static void conf_path(char *out, size_t n) {
	const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
	if (x && *x) snprintf(out, n, "%s/xplora-de/outputs.conf", x);
	else snprintf(out, n, "%s/.config/xplora-de/outputs.conf", h ? h : "/tmp");
}

void outputs_publish(struct xde_server *server) {
	if (!server->out_mgr) return;
	struct wlr_output_configuration_v1 *cfg = wlr_output_configuration_v1_create();
	if (!cfg) return;
	struct xde_output *xo;
	wl_list_for_each(xo, &server->outputs, link) {
		struct wlr_output_configuration_head_v1 *h =
			wlr_output_configuration_head_v1_create(cfg, xo->wlr_output);
		if (!h) continue;
		struct wlr_box box;
		wlr_output_layout_get_box(server->output_layout, xo->wlr_output, &box);
		h->state.enabled = xo->wlr_output->enabled && !wlr_box_empty(&box);
		h->state.x = box.x;
		h->state.y = box.y;
	}
	wlr_output_manager_v1_set_configuration(server->out_mgr, cfg);
}

static void save(struct xde_server *server) {
	char path[512], tmp[520];
	conf_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	/* keep lines of outputs that are not plugged in now */
	char keep[32][160];
	int nkeep = 0;
	FILE *f = fopen(path, "r");
	if (f) {
		char line[160], name[64];
		while (fgets(line, sizeof(line), f) && nkeep < 32) {
			if (sscanf(line, "%63s", name) != 1) continue;
			bool here = false;
			struct xde_output *xo;
			wl_list_for_each(xo, &server->outputs, link)
				if (!strcmp(xo->wlr_output->name, name)) here = true;
			if (!here) snprintf(keep[nkeep++], 160, "%s", line);
		}
		fclose(f);
	}
	f = fopen(tmp, "w");
	if (!f) return;
	for (int i = 0; i < nkeep; i++) fputs(keep[i], f);
	struct xde_output *xo;
	wl_list_for_each(xo, &server->outputs, link) {
		struct wlr_output *wo = xo->wlr_output;
		struct wlr_box box;
		wlr_output_layout_get_box(server->output_layout, wo, &box);
		fprintf(f, "%s %d %d %d %.3f %d %d %d %d\n", wo->name, wo->width, wo->height, wo->refresh,
			wo->scale, box.x, box.y, !wlr_box_empty(&box), wo->transform);
	}
	fclose(f);
	rename(tmp, path);
}

bool outputs_restore(struct xde_server *server, struct wlr_output *wo, struct wlr_output_state *st,
		int *x, int *y) {
	*x = *y = INT32_MIN;
	bool off = false;
	char path[512], line[160], name[64];
	conf_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) return false;
	while (fgets(line, sizeof(line), f)) {
		int w, h, r, px, py, en = 1, tr = 0;
		float sc;
		int n = sscanf(line, "%63s %d %d %d %f %d %d %d %d", name, &w, &h, &r, &sc, &px, &py, &en, &tr);
		if (n < 7 || strcmp(name, wo->name)) continue;
		off = !en;
		if (off) continue;
		if (tr >= 0 && tr <= WL_OUTPUT_TRANSFORM_FLIPPED_270)
			wlr_output_state_set_transform(st, tr);
		struct wlr_output_mode *m, *best = NULL;
		wl_list_for_each(m, &wo->modes, link)
			if (m->width == w && m->height == h &&
					(!best || abs(m->refresh - r) < abs(best->refresh - r))) best = m;
		if (best) wlr_output_state_set_mode(st, best);
		else if (wl_list_empty(&wo->modes)) wlr_output_state_set_custom_mode(st, w, h, r);
		if (sc >= 0.5f && sc <= 4) wlr_output_state_set_scale(st, sc);
		*x = px;
		*y = py;
	}
	fclose(f);
	return off;
}

static bool apply(struct xde_server *server, struct wlr_output_configuration_v1 *cfg, bool test) {
	struct wlr_output_configuration_head_v1 *h;
	int on = 0;
	wl_list_for_each(h, &cfg->heads, link) if (h->state.enabled) on++;
	if (!on) return false; /* never leave the user with no screen at all */
	if (!test && !apply(server, cfg, true)) return false;
	bool ok = true;
	if (!test) server->out_applying = true;
	/* Enable replacements before disabling any working screen. */
	for (int pass = 0; pass < 2; pass++) {
		wl_list_for_each(h, &cfg->heads, link) {
			if (h->state.enabled != (pass == 0)) continue;
			struct wlr_output_state st;
			wlr_output_state_init(&st);
			wlr_output_head_v1_state_apply(&h->state, &st);
			struct xde_output *o = output_for(server, h->state.output);
			ok = ok && o && output_modeset(o, &st, test);
			wlr_output_state_finish(&st);
		}
	}
	if (test) return ok;
	wl_list_for_each(h, &cfg->heads, link) {
		struct wlr_output *wo = h->state.output;
		if (ok) output_for(server, wo)->temporary = false;
		if (!wo->enabled) { wlr_output_layout_remove(server->output_layout, wo); continue; }
		if (!ok && !h->state.enabled) continue;
		struct wlr_output_layout_output *lo = wlr_output_layout_get(server->output_layout, wo);
		if (lo) { wlr_output_layout_add(server->output_layout, wo, h->state.x, h->state.y); continue; }
		lo = wlr_output_layout_add(server->output_layout, wo, h->state.x, h->state.y);
		struct wlr_scene_output *so = wlr_scene_get_scene_output(server->scene, wo);
		if (!so) so = wlr_scene_output_create(server->scene, wo);
		if (lo && so) wlr_scene_output_layout_add_output(server->scene_layout, lo, so);
	}
	server->out_applying = false;
	server->layout_change.notify(&server->layout_change, NULL); /* wallpaper, bars, windows */
	if (ok) save(server);
	return ok;
}

static void handle(struct xde_server *server, struct wlr_output_configuration_v1 *cfg, bool test) {
	if (apply(server, cfg, test)) wlr_output_configuration_v1_send_succeeded(cfg);
	else wlr_output_configuration_v1_send_failed(cfg);
	wlr_output_configuration_v1_destroy(cfg);
	if (!test) outputs_publish(server);
}
static void on_apply(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, out_apply);
	handle(server, data, false);
}
static void on_test(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, out_test);
	handle(server, data, true);
}

void outputs_init(struct xde_server *server) {
	server->out_mgr = wlr_output_manager_v1_create(server->wl_display);
	server->out_apply.notify = on_apply;
	wl_signal_add(&server->out_mgr->events.apply, &server->out_apply);
	server->out_test.notify = on_test;
	wl_signal_add(&server->out_mgr->events.test, &server->out_test);
}

void outputs_finish(struct xde_server *server) {
	if (!server->out_mgr) return;
	wl_list_remove(&server->out_apply.link);
	wl_list_remove(&server->out_test.link);
}
