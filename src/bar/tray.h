#ifndef XDE_TRAY_H
#define XDE_TRAY_H
#include <stdio.h>
#include <systemd/sd-bus.h>
#include "shell.h"

#define TRAY_W 28
enum { TRAY_LEFT, TRAY_RIGHT, TRAY_MIDDLE };

bool tray_init(sd_bus *bus);
int tray_count(void);
int tray_total(void);
void tray_limit(int slots);
const char *tray_label(int row);
const char *tray_policy(int row);
void tray_change(int row, int step);
void tray_draw(struct canvas *c, int x, int top, int hover, int press);
void tray_click(int k, int button, int cx);
void tray_scroll(int k, double delta);
void tray_drop(int from, int to);
bool tray_menu_open(void);
bool tray_owns(struct wl_surface *s);
void tray_menu_close(void);
void tray_motion(double x, double y);
void tray_leave(void);
void tray_button(bool pressed, int button, uint32_t time);
void tray_redraw(void);
void tray_dump(FILE *f, int x0, int cy);
#endif
