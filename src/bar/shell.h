#ifndef XDE_SHELL_H
#define XDE_SHELL_H
/* State shared by the taskbar and the Start menu (same process, one connection). */
#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "../common/paint.h"
#include "../common/themefile.h"

#define BAR_H 48
#define TILE 40
#define GAP 4
#define MAXWIN 64

struct win {
	struct zwlr_foreign_toplevel_handle_v1 *h;
	char *title, *app_id;
	bool activated, minimized, pending_activated, pending_minimized;
};

struct buf {
	struct wl_buffer *wl;
	uint32_t *px;
	size_t size;
	bool busy;
	int w, h;
};

struct bar_state {
	struct wl_display *dpy;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_pointer *ptr;
	struct zwlr_layer_shell_v1 *ls;
	struct zwlr_foreign_toplevel_manager_v1 *ftl;
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *lsurf;
	struct buf bufs[2];
	struct wl_surface *ptr_surf;
	struct wl_keyboard *kbd;
	int w, h;
	bool configured, dirty, frame_pending;
	struct win wins[MAXWIN];
	int nwin;
	int hover, press; /* item index: -1 none, 0 start, 1..n windows, 1000 clock */
	double px, py;
	struct xde_theme theme;
	struct fcft_font *font, *font_big;
	char conf[512], confdir[512];
	const char *datadir;
	char clock_l1[16], clock_l2[32];
};
extern struct bar_state b;

/* Free (not busy) shm buffer of w x h from the pair, (re)created as needed. */
struct buf *shm_buf(struct buf bufs[2], int w, int h);
void shm_bufs_free(struct buf bufs[2]);
uint32_t tile_color(const char *s);
/* Rounded colored square with the first letter of name (until real icons). */
void draw_letter_tile(struct canvas *c, int x, int y, int size, const char *name);

/* Start menu (menu.c) */
void menu_toggle(void);
bool menu_is_open(void);
bool menu_owns(struct wl_surface *s);
void menu_close(void);
void menu_motion(double x, double y);
void menu_leave(void);
void menu_button(bool pressed);
void menu_redraw(void);
extern const struct wl_keyboard_listener menu_kbd_listener;

/* Notifications (notify.c) */
struct pollfd;
bool notify_init(void);
int notify_pollfds(struct pollfd *p);
void notify_dispatch(struct pollfd *p);
bool notify_owns(struct wl_surface *s);
void notify_motion(double x, double y);
void notify_leave(void);
void notify_button(bool pressed);
void notify_redraw(void);
struct sd_bus;
struct sd_bus *notify_bus(void);

/* Taskbar redraw (bar.c) */
void draw_bar(void);

/* Quick settings + volume OSD (qs.c) */
void draw_speaker(struct canvas *c, float x, float y, float s, float vol, bool muted,
	uint32_t color);
bool qs_is_open(void);
bool qs_owns(struct wl_surface *s);
void qs_toggle(void);
void qs_close(void);
void qs_motion(double x, double y);
void qs_leave(void);
void qs_button(bool pressed);
void qs_command(const char *cmd);
void qs_scroll(double delta);
void qs_pollfd(struct pollfd *p);
void qs_dispatch(struct pollfd *p);
void qs_redraw(void);
bool qs_key(uint32_t sym, const char *utf8);
int qs_button_w(void);
void draw_net_glyph(struct canvas *c, float x, float y, uint32_t color);
void draw_bt_glyph(struct canvas *c, float x, float y, uint32_t color);

#endif
