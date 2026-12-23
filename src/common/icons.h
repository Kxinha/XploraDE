#ifndef XDE_ICONS_H
#define XDE_ICONS_H
/* Freedesktop icon theme lookup (PNG + SVG via nanosvg) with a small cache.
 * Theme: "icon_theme" in xde.conf, else the KDE one, else Papirus/breeze/Adwaita,
 * always falling back through Inherits= to hicolor and /usr/share/pixmaps. */
#include <stdbool.h>
#include <stdint.h>
#include "paint.h"

/* Theme name from xde.conf (NULL or "" = automatic). Call before the first lookup;
 * calling again with another name drops the cache. */
bool icons_set_theme(const char *conf_path); /* true: another theme than before */
/* Premultiplied ARGB, size x size, owned by the cache. name may be an absolute path.
 * NULL when nothing was found (also cached, so misses stay cheap). */
const uint32_t *icon_get(const char *name, int size);
/* Draws the icon; false when there is none (caller draws its fallback). */
bool icon_draw(struct canvas *c, int x, int y, int size, const char *name);
/* First icon of a list that exists ("a;b;c"), handy for fallbacks. */
bool icon_draw_any(struct canvas *c, int x, int y, int size, const char *names);
/* Icon name for an app id (wayland app_id or .desktop id), from its .desktop Icon=. */
const char *icon_for_app(const char *app_id);
/* Drops one picture from the cache (used once, for somebody else). */
void icon_forget(const char *name, int size);
void icons_clear(void);
#endif
