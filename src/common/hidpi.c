#define _GNU_SOURCE
#include <string.h>
#include "hidpi.h"
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

static struct wp_fractional_scale_manager_v1 *mgr;
static struct wp_viewporter *vpr;
static struct hs {
	struct wl_surface *s;
	struct wp_fractional_scale_v1 *fs;
	struct wp_viewport *vp;
	uint32_t v120; /* scale * 120; 0 until told */
	bool mapped;   /* the viewport has a destination */
	void (*redraw)(void *);
	void *data;
} *list;
static int n;

bool hidpi_global(struct wl_registry *r, uint32_t name, const char *iface) {
	if (!strcmp(iface, "wp_fractional_scale_manager_v1") && !mgr)
		mgr = wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1);
	else if (!strcmp(iface, "wp_viewporter") && !vpr)
		vpr = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
	else return false;
	return true;
}

static struct hs *find(struct wl_surface *s) {
	for (int i = 0; i < n; i++) if (list[i].s == s) return &list[i];
	return NULL;
}
static float scale_of(const struct hs *h) { return h && h->v120 > 120 ? h->v120 / 120.0f : 0; }

static void preferred(void *data, struct wp_fractional_scale_v1 *fs, uint32_t v120) {
	struct hs *h = find(data);
	if (!h || h->v120 == v120) return;
	float was = scale_of(h);
	h->v120 = v120;
	if (scale_of(h) != was && h->redraw) h->redraw(h->data);
}
static const struct wp_fractional_scale_v1_listener fs_listener = { .preferred_scale = preferred };

void hidpi_add(struct wl_surface *s, void (*redraw)(void *), void *data) {
	if (!mgr || !vpr) return;
	struct hs *m = realloc(list, (n + 1) * sizeof(*m));
	if (!m) return;
	list = m;
	list[n] = (struct hs){ .s = s, .redraw = redraw, .data = data,
		.fs = wp_fractional_scale_manager_v1_get_fractional_scale(mgr, s) };
	wp_fractional_scale_v1_add_listener(list[n++].fs, &fs_listener, s);
}
void hidpi_del(struct wl_surface *s) {
	struct hs *h = find(s);
	if (!h) return;
	if (h->vp) wp_viewport_destroy(h->vp);
	wp_fractional_scale_v1_destroy(h->fs);
	*h = list[--n];
}

struct canvas hidpi_canvas(struct wl_surface *s, int w, int h) {
	float k = scale_of(find(s));
	struct canvas c = { .w = w, .h = h, .s = k, .pw = w, .ph = h };
	if (k > 0) { c.pw = (int)(w * k + 0.5f); c.ph = (int)(h * k + 0.5f); }
	return c;
}

void hidpi_attach(struct wl_surface *s, struct wl_buffer *buf, int w, int h) {
	struct hs *e = find(s);
	bool scaled = scale_of(e) > 0;
	if (scaled && !e->vp) e->vp = wp_viewporter_get_viewport(vpr, s);
	if (scaled) wp_viewport_set_destination(e->vp, w, h);
	else if (e && e->mapped) wp_viewport_set_destination(e->vp, -1, -1);
	if (e) e->mapped = scaled;
	wl_surface_attach(s, buf, 0, 0);
	hidpi_damage(s, 0, 0, w, h);
}

void hidpi_damage(struct wl_surface *s, int x, int y, int w, int h) {
	float k = scale_of(find(s));
	if (k > 0) {
		int x0 = (int)(x * k) - 1, y0 = (int)(y * k) - 1;
		wl_surface_damage_buffer(s, x0 < 0 ? 0 : x0, y0 < 0 ? 0 : y0, (int)(w * k) + 3, (int)(h * k) + 3);
	} else wl_surface_damage_buffer(s, x, y, w, h);
}
