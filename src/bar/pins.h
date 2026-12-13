#ifndef XDE_PINS_H
#define XDE_PINS_H
#include <stdbool.h>
#include <stdio.h>
#include <wayland-client.h>

#define MAXPIN 24
struct pin { char id[160], name[128], exec[512], icon[128], wmclass[128]; bool terminal; };

void pins_load(void);
int pins_n(void);
const struct pin *pins_get(int i);
bool pins_match(int i, const char *app_id);
int pins_index_of_app(const char *app_id);
bool pins_desktop_for_app(const char *app_id, char *out, size_t n);
bool pins_has(const char *desktop_id);
void pins_toggle(const char *desktop_id);
void pins_move(int from, int to);
void pins_launch(int i);

bool taskmenu_open(void);
bool taskmenu_owns(struct wl_surface *s);
void taskmenu_close(void);
void taskmenu_show(int pin, int win, const char *app_id, int along);
void taskmenu_motion(double x, double y);
void taskmenu_button(bool pressed);
void taskmenu_dump(FILE *f);
#endif
