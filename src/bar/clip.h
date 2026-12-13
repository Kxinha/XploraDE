#ifndef XDE_CLIP_H
#define XDE_CLIP_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <wayland-client.h>
struct pollfd;
void clip_bind(struct wl_registry *r, uint32_t name, uint32_t ver);
void clip_init(void);
void clip_reload(void);          /* xde.conf changed */
void clip_pollfd(struct pollfd *p);
void clip_dispatch(struct pollfd *p);
void clip_clear(void);           /* drop every item that is not pinned */
void clip_toggle(void);          /* Super+V */
bool clip_open(void);
bool clip_owns(struct wl_surface *s);
void clip_close(void);
void clip_redraw(void);
void clip_motion(double x, double y);
void clip_leave(void);
void clip_button(bool pressed);
void clip_scroll(double d);
bool clip_key(uint32_t sym);
void clip_dump(FILE *f);
#endif
