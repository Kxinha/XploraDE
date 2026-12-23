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
#include "../common/icons.h"
#include "../common/hidpi.h"

#define BAR_H 48
#define TILE 40
#define GAP 4
#define MAXWIN 64

struct win {
	struct zwlr_foreign_toplevel_handle_v1 *h;
	char *title, *app_id;
	bool activated, minimized, pending_activated, pending_minimized, icon_changed;
	struct wl_output *outs[16]; /* where it is; none = on another desktop */
	int nouts;
	bool moved;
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
	struct wp_viewporter *vp;
	struct wl_subcompositor *subcomp;
	struct wl_registry *reg;
	struct wl_surface *kb_surf;  /* surface with our keyboard focus */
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
	char conf[512], confdir[512], bar_conf[544];
	struct wl_output *active_output;
	const char *datadir;
	char clock_l1[16], clock_l2[32];
};
extern struct bar_state b;

/* Free (not busy) shm buffer of w x h from the pair, (re)created as needed. */
struct buf *shm_buf(struct buf bufs[2], int w, int h);
/* The same for a surface of w x h units: c is ready to draw on, at the scale of its screen. */
struct buf *surf_buf(struct wl_surface *s, struct buf bufs[2], int w, int h, struct canvas *c);
void shm_bufs_free(struct buf bufs[2]);
uint32_t tile_color(const char *s);
/* Rounded colored square with the first letter of name (until real icons). */
void draw_letter_tile(struct canvas *c, int x, int y, int size, const char *name);
/* Real icon (Icon= name, else looked up from the app id), letter tile as the last resort. */
void draw_app_icon(struct canvas *c, int x, int y, int size, const char *app_id, const char *icon);

/* Start menu (menu.c) */
void menu_toggle(void);
bool menu_is_open(void);
bool menu_owns(struct wl_surface *s);
void menu_close(void);
void menu_motion(double x, double y);
void menu_leave(void);
void menu_button(uint32_t button, bool pressed);
void menu_scroll(double delta);
void menu_redraw(void);
extern const struct wl_keyboard_listener menu_kbd_listener;

/* Start menu pick mode: the chosen app goes to cb instead of launching. */
void menu_pick(void (*cb)(const char *desktop_path, const char *name));
/* Modifier state from the shared keyboard. */
bool kb_ctrl(void);
bool kb_shift(void);

/* Desktop icons + right click menu (desktop.c) */
#include <stdio.h>
void desktop_init(void);
void desktop_output_add(uint32_t name, struct wl_output *out);
void desktop_output_remove(uint32_t name);
bool desktop_owns(struct wl_surface *s);
void desktop_enter(struct wl_surface *s, double x, double y);
void desktop_leave(struct wl_surface *s);
void desktop_motion(double x, double y);
void desktop_button(uint32_t button, bool pressed, uint32_t time, bool ctrl, bool shift);
bool desktop_kb_owns(struct wl_surface *s);
void desktop_kb_enter(struct wl_surface *s);
void desktop_kb_leave(struct wl_surface *s);
void desktop_key(uint32_t sym, const char *utf8, bool ctrl);
int desktop_fd(void);
void desktop_dispatch(void);
void desktop_redraw(void);
void desktop_add_shortcut(const char *desktop_path);
void desktop_dump(FILE *f);

/* Virtual desktops (desks.c) */
void desks_bind(struct wl_registry *r, uint32_t name);
int desks_n(void);
int desks_current(void);
void desks_go(int i);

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
void wins_forget_output(struct wl_output *o);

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
void qs_dump(FILE *f);
enum module { START, TASKS, DESKS, TRAY, BLUETOOTH, NETWORK, SOUND, CLOCK, BELL, MODULES };
enum { HIT_CLOCK = 1000, HIT_BELL, HIT_DESK = 1100 /* + desktop */, HIT_SOUND = 2000, HIT_NETWORK, HIT_BT, HIT_TRAY = 3000 };
void qs_show(int part);
int qs_part(void);
enum panel_kind { PANEL_NONE, CALENDAR, HISTORY, CUSTOMIZE, ICONS };
int panel_current(void);
void panel_toggle(int kind);
void panel_close(void);
bool panel_owns(struct wl_surface *s);
void panel_motion(double x, double y);
void panel_button(bool pressed);
void panel_scroll(double delta);
void panel_redraw(void);
void panel_dump(FILE *f);
void panel_record(uint32_t id, const char *app, const char *title, const char *body);
void panel_forget(uint32_t id);
bool panel_unread(void);
void notify_center(bool showing);
void notify_dismiss(uint32_t id);
extern int bar_order[MODULES];
extern bool bar_hidden[MODULES], bar_left, bar_vertical, bar_main_only;
extern int bar_align, bar_pos; /* align: 0 center, 1 left, 2 Start left + windows centered; pos: bottom top left right */
void bars_sync(bool rebuild);
void popup_anchor(struct zwlr_layer_surface_v1 *ls, bool corner);
/* set_margin that also clears an auto hidden bar (it reserves no space) */
void bar_margin(struct zwlr_layer_surface_v1 *ls, int top, int right, int bottom, int left);
extern bool bar_autohide, bar_transparent, bar_locked;
extern int bar_opacity; /* percent, used when transparent */
void bar_save(void);
void draw_net_glyph(struct canvas *c, float x, float y, uint32_t color);
void draw_bt_glyph(struct canvas *c, float x, float y, uint32_t color);

#endif
