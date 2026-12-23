#ifndef XDE_SETTINGS_UI_H
#define XDE_SETTINGS_UI_H
/* Widgets of the Settings window (settings.c) for pages that live in their own
 * file (pages.c). Every row function returns the y below what it drew. */
#include <stdbool.h>
#include "../common/paint.h"
#include "../common/themefile.h"

struct ui {
	const struct xde_theme *t;
	struct fcft_font *font, *semi, *small, *title, *mono;
	const char *conf;      /* xde.conf */
	int hover, h;          /* id under the pointer, window height */
};
const struct ui *ui(void);
int ui_text(struct canvas *c, struct fcft_font *f, const char *s, int x, int cy, int maxx, uint32_t col);
void ui_hit(int x, int y, int w, int h, int id);
void ui_card(struct canvas *c, int x, int y, int w, int h);
void ui_button(struct canvas *c, int x, int y, int w, const char *label, bool primary, int id);
void ui_radio(struct canvas *c, float cx, float cy, bool on);
void ui_toggle(struct canvas *c, int x, int y, bool on, int id);
void ui_sep(struct canvas *c, int x0, int y, int cw);
int ui_toggle_row(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub, bool on, int id);
/* "-" is id, "+" is id + 1 */
int ui_stepper(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub, const char *val, int id);
int ui_choice_row(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub,
	const char **opts, int n, int cur, int id0);
int ui_conf_int(const char *key, int def);

/* pages.c; its hit ids are 2000 and up */
#define H_PAGES 2000
int page_defaults(struct canvas *c, int x0, int y, int cw);
int page_startup(struct canvas *c, int x0, int y, int cw);
int page_power(struct canvas *c, int x0, int y, int cw);
int night_card(struct canvas *c, int x0, int y, int cw);  /* end of the Display page */
int desks_card(struct canvas *c, int x0, int y, int cw);  /* Taskbar page */
void pages_click(int id);
void pages_leave(void);   /* the page changed: drop the lists */

/* about.c; its hit ids are 9000 and up */
#define H_ABOUT 9000
int page_about(struct canvas *c, int x0, int y, int cw);
void about_click(int id);
void about_leave(void);
bool about_busy(void);    /* an update runs: call about_tick now and then */
bool about_tick(void);    /* true: something new to draw */
/* monitor i: "Display DP-4" and what it is; false after the last one */
bool ui_display(int i, char *name, size_t nl, char *what, size_t wl);
#endif
