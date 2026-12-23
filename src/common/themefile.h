#ifndef XDE_THEMEFILE_H
#define XDE_THEMEFILE_H
/* Theme files shared by the compositor and the shell clients.
 * <datadir>/themes/NAME.theme holds "key = #rrggbb|#aarrggbb" lines,
 * $XDG_CONFIG_HOME/xplora-de/xde.conf holds "theme = NAME". */
#include <stdbool.h>
#include <stdint.h>

struct xde_theme {
	char name[64];
	uint32_t title_active, title_inactive, fg_active, fg_inactive;
	uint32_t border_active, border_inactive;
	uint32_t btn_hover, btn_press, close_hover, close_press, close_fg;
	uint32_t desktop, accent, link; /* link: text that acts, readable on the panel */
	uint32_t bar_bg, bar_fg, bar_fg2, bar_hover, bar_press, bar_border, indicator;
	uint32_t menu_bg, menu_border, menu_field, menu_field_border;
	uint32_t menu_sel, sel_bg;     /* under the pointer; chosen (goes with an accent line) */
	uint32_t btn_bg, btn_border;
};

/* Fills dir (xplora-de config dir) and conf (xde.conf path). */
void themefile_paths(char *dir, int dirlen, char *conf, int conflen);
/* Loads the theme named in conf from datadir; falls back to the built in Dark. */
void themefile_load(struct xde_theme *t, const char *conf, const char *datadir);
/* One theme by name (no conf), for previews. */
bool themefile_load_name(struct xde_theme *t, const char *datadir, const char *name);
/* Value of "key" in conf (or def). */
void themefile_conf_get(const char *conf, const char *key, char *out, int outlen,
	const char *def);
bool themefile_conf_set(const char *conf, const char *key, const char *value);
bool themefile_read_kv(const char *path,
	void (*fn)(void *, const char *, const char *), void *data);

#endif
