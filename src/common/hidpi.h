#ifndef XDE_HIDPI_H
#define XDE_HIDPI_H
/* Sharp drawing on scaled screens (125%, 150%...): wp_fractional_scale_v1 tells
 * the scale of a surface, we draw that many pixels and wp_viewport maps them back
 * to the size in units. At 100% nothing here runs. */
#include <stdbool.h>
#include <wayland-client.h>
#include "paint.h"

/* registry handler: true when the global was one of ours */
bool hidpi_global(struct wl_registry *r, uint32_t name, const char *iface);
/* after wl_surface creation; redraw runs when the scale changes */
void hidpi_add(struct wl_surface *s, void (*redraw)(void *), void *data);
void hidpi_del(struct wl_surface *s); /* before wl_surface_destroy */
/* canvas of w x h units for s: px is filled in by the caller, who allocates
 * hidpi_pixels() of them */
struct canvas hidpi_canvas(struct wl_surface *s, int w, int h);
/* attach a buffer drawn on such a canvas and damage all of it (commit is yours) */
void hidpi_attach(struct wl_surface *s, struct wl_buffer *buf, int w, int h);
/* damage in units */
void hidpi_damage(struct wl_surface *s, int x, int y, int w, int h);
#endif
