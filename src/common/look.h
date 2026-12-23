#ifndef XDE_LOOK_H
#define XDE_LOOK_H
/* The look of Xplora DE in one place: flat frames, thin lines and tinted
 * selections in the style of KDE's Breeze. Every program draws its frames,
 * buttons, fields and switches here, so a change shows up everywhere. */
#include "paint.h"
#include "themefile.h"

#define LOOK_R 5       /* corner radius of windows, popups, buttons and fields */

/* text or glyphs on top of the plain accent color */
uint32_t look_on_accent(const struct xde_theme *t);
/* b over a, k = 0..1 (both opaque) */
uint32_t look_mix(uint32_t a, uint32_t b, float k);
/* popup or dialog: panel color, 1 px frame */
void look_panel(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t);
/* list row, menu entry: under the pointer, or the chosen one */
void look_hover(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t);
void look_sel(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t);
/* push button. on = default action of a dialog, or the chosen one of a group */
void look_button(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t, bool hover, bool on);
/* text field; the frame takes the accent while it has the keyboard */
void look_field(struct canvas *c, int x, int y, int w, int h, const struct xde_theme *t, bool focus);
/* 40 x 20 */
void look_switch(struct canvas *c, int x, int y, const struct xde_theme *t, bool on, bool hover);
/* 18 px across, around cx, cy */
void look_radio(struct canvas *c, float cx, float cy, const struct xde_theme *t, bool on);
/* groove from x0 to x1 at height cy with its round handle, v = 0..1 */
void look_slider(struct canvas *c, int x0, int x1, int cy, const struct xde_theme *t, float v, bool muted, bool hot);
/* the groove alone (OSD) */
void look_groove(struct canvas *c, int x0, int x1, int cy, const struct xde_theme *t, float v, bool muted);
/* title bar arrows and lists: chevron pointing up (-1), down (1) or right (2), left (-2) */
void look_chevron(struct canvas *c, float cx, float cy, float r, int dir, float width, uint32_t color);
/* Xplora DE mark, r = middle to corner */
void look_logo(struct canvas *c, float cx, float cy, float r, const struct xde_theme *t);
/* "show the password" */
void look_eye(struct canvas *c, float cx, float cy, uint32_t color);

#endif
