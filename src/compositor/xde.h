#ifndef XDE_H
#define XDE_H
#include <assert.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <wlr/backend.h>
#include <wlr/backend/headless.h>
#include <wlr/backend/multi.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_tearing_control_v1.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/xwayland.h>
#include <xcb/xproto.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

#include <pixman.h>
#include <fcft/fcft.h>
#include "../common/themefile.h"
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>

#define XDE_TITLE_H 30
#define XDE_BTN_W 28
#define XDE_RADIUS 5
#define XDE_EDGE 6
#define XDE_MAXWS 9

enum xde_btn { XDE_BTN_NONE = -1, XDE_BTN_MIN = 0, XDE_BTN_MAX, XDE_BTN_CLOSE };

enum xde_cursor_mode {
	XDE_CURSOR_PASSTHROUGH,
	XDE_CURSOR_MOVE,
	XDE_CURSOR_RESIZE,
};

struct xde_server {
	struct wl_display *wl_display;
	struct wlr_backend *backend;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;

	struct wlr_xdg_shell *xdg_shell;
	struct wl_listener new_xdg_toplevel;
	struct wlr_compositor *compositor;
	struct wlr_xwayland *xwayland;   /* lazy: Xwayland starts on the first X client */
	struct wl_listener new_xw_surface, xw_ready;
	struct wlr_scene_tree *unmanaged; /* X menus/tooltips (override redirect) */
	struct wl_listener new_xdg_popup;
	struct wl_list toplevels;

	struct wlr_cursor *cursor;
	const char *cursor_name;         /* shape shown now, "client" = picked by a program */
	struct wlr_xcursor_manager *cursor_mgr;
	struct wl_listener cursor_motion;
	struct wl_listener cursor_motion_absolute;
	struct wl_listener cursor_button;
	struct wl_listener cursor_axis;
	struct wl_listener cursor_frame;

	struct wlr_seat *seat;
	struct wl_listener new_input;
	struct wl_listener request_cursor;
	struct wl_listener pointer_focus_change;
	struct wl_listener request_set_selection;
	struct wl_list keyboards;
	struct wl_list pointers; /* xde_pointer */
	struct xde_mouse {
		double speed, scroll;    /* -1..1, wheel multiplier */
		bool flat, left_handed, natural, tp_tap, tp_natural, tp_dwt;
		int cursor_size;
		char cursor_theme[64];
	} mouse;
	enum xde_cursor_mode cursor_mode;
	struct xde_toplevel *grabbed_toplevel;
	double grab_x, grab_y;
	struct wlr_box grab_geobox;
	uint32_t resize_edges;

	struct wlr_output_layout *output_layout;
	struct wl_list outputs;
	struct wl_listener new_output;
	struct wl_listener layout_change;

	/* test control fifo (XDE_CTL) */
	int ctl_fd;
	bool fake_alt;
	struct xde_toplevel *focused;
	int cascade;

	struct wl_list all_toplevels; /* xde_toplevel.all_link, mapped or not */
	struct wlr_xdg_decoration_manager_v1 *deco_mgr;
	struct wl_listener new_decoration;
	struct xde_theme theme;
	struct fcft_font *font;
	struct xde_toplevel *hover; /* toplevel whose title bar has a hovered button */
	int inotify_fd;
	struct wlr_scene_tree *layer_tree[4]; /* background, bottom, top, overlay */
	struct wlr_scene_tree *windows;
	struct wlr_scene_tree *fs_tree;        /* fullscreen windows, above top layer */
	struct wlr_tearing_control_manager_v1 *tearing_mgr;
	int tear_mode;                         /* 0 off, 1 when the game asks (async hint) */
	int vrr_mode;                          /* 0 off, 1 fullscreen only, 2 always */
	struct wlr_layer_shell_v1 *layer_shell;
	struct wl_listener new_layer_surface;
	struct wlr_surface *layer_excl; /* password window: keeps the keyboard whatever is clicked */
	struct wlr_surface *layer_kb; /* layer surface holding keyboard focus (menu) */
	struct wlr_surface *desktop_kb; /* desktop (bottom layer) clicked last: keyboard goes back here */
	struct wlr_virtual_keyboard_manager_v1 *vkbd_mgr;
	struct wl_listener new_vkbd;
	struct wl_list layers;
	struct wlr_foreign_toplevel_manager_v1 *ftl_mgr;
	double press_x, press_y;
	struct wlr_scene_rect *bg;
	struct wlr_scene_tree *wall_tree;      /* wallpaper buffers, one per output */
	char wall_path[512];                   /* loaded wallpaper ("" = flat color) */
	struct wlr_output_manager_v1 *out_mgr;
	struct wl_listener out_apply, out_test;
	bool out_applying;
	bool cursor_placed;
	struct xde_toplevel *btn_win; /* title bar button being pressed */
	char config_path[512];
	/* keyboard page of Settings (xde.conf): repeat, layout, custom shortcuts */
	int repeat_rate, repeat_delay;
	char kb_layout[64], kb_variant[64];
	struct xde_bind { uint32_t mods; uint32_t sym; char cmd[256]; } binds[16];
	int nbinds;
	uint32_t last_title_click;
	struct xde_toplevel *last_title_win;
	char ctl_buf[4096];
	size_t ctl_len;
	/* desktop shortcuts */
	bool super_tap;              /* Super pressed alone so far: release opens Start */
	bool switching;              /* Alt+Tab switcher on screen */
	int sw_sel, sw_n;
	struct xde_toplevel *sw_list[16];
	struct wlr_scene_buffer *switcher;
	/* drag to an edge: snap preview */
	struct wlr_scene_tree *snap_tree;
	struct wlr_scene_rect *snap_rect[5];
	int snap_zone;               /* previewed now: a drop takes it */
	int snap_want;               /* under the mouse, maybe still waiting (border between screens) */
	struct wlr_box snap_u;       /* free area snap_want belongs to */
	struct wl_event_source *snap_timer;
	struct wlr_screencopy_manager_v1 *screencopy;
	/* implicit pointer grab: while a button is held the pressed surface keeps
	 * the pointer, even outside its bounds (drags, text selection) */
	/* Mouse over the wallpaper: motion held back so the shell wakes once per
	 * DESK_MOTION_MS instead of once per event of a 1000+ Hz mouse. */
	struct wl_event_source *desk_timer;
	struct wlr_surface *desk_surf; /* only compared, never dereferenced */
	double desk_sx, desk_sy;
	uint32_t desk_time, desk_sent;
	bool desk_pending, desk_armed, desk_quiet;
	struct wlr_surface *grab_surf;
	double grab_ox, grab_oy;
	/* pointer.c: drag and drop, pointer lock, relative motion */
	struct wlr_scene_tree *drag_tree;
	struct wlr_drag *drag;            /* running drag, NULL if none */
	struct wlr_drag_icon *drag_icon;
	struct wl_listener request_start_drag, start_drag, drag_destroy, drag_icon_destroy;
	struct wlr_pointer_constraints_v1 *constraints;
	struct wlr_pointer_constraint_v1 *constraint; /* the one in force */
	struct wlr_relative_pointer_manager_v1 *relative;
	struct wl_listener new_constraint, kb_focus_change;
	/* workspaces.c */
	int ws, nws; /* current desktop, how many */
	struct wlr_ext_workspace_manager_v1 *ws_mgr;
	struct wlr_ext_workspace_group_handle_v1 *ws_group;
	struct wlr_ext_workspace_handle_v1 *ws_handle[XDE_MAXWS];
	struct wl_listener ws_commit;
	/* idle.c: times in ms, limits 0 = never */
	int64_t act, act_sent;
	int idle_unit, idle_off, idle_lock, idle_suspend;
	bool screens_off, idle_locked, idle_suspended, idle_armed;
	struct wl_event_source *idle_timer;
	struct wlr_idle_notifier_v1 *idle_notifier;
	struct wlr_idle_inhibit_manager_v1 *idle_inhibit;
	struct wlr_output_power_manager_v1 *power_mgr;
	struct wl_listener new_inhibitor, power_set;
	/* color.c */
	int night_mode, night_temp, night_shown, night_from, night_to; /* mode: 0 off, 1 on, 2 by the clock */
	bool night_on;
	int soft_bright; /* percent, monitors without a backlight */
	struct wl_event_source *night_timer;
	struct wl_listener request_set_primary, request_shape;
	/* shell.c: xde-bar, started again when it dies */
	const char *bar_cmd;
	struct wl_event_source *bar_exit, *bar_timer;
	int64_t bar_started;
	int bar_fails;
	struct fcft_font *font_big;
	/* session lock */
	struct wlr_session_lock_manager_v1 *lock_mgr;
	struct wlr_session_lock_v1 *lock; /* live locker, NULL if none */
	bool greeter;                     /* -g: login screen mode, exit when the greeter unlocks */
	bool locked;                      /* true until a locker unlocks, even if it died */
	struct wl_listener new_lock, lock_new_surface, lock_unlock, lock_destroy;
	struct wlr_scene_tree *lock_tree;
	struct wlr_scene_rect *lock_cover;
	struct wl_event_source *lock_timer;
	time_t lock_spawned;
};

struct xde_output {
	struct wl_list link;
	struct xde_server *server;
	struct wlr_output *wlr_output;
	struct wl_listener frame;
	struct wl_listener request_state;
	struct wl_listener destroy;
	struct output_copy *copy;
	bool dpms_off;  /* switched off by idle: still part of the desktop */
	bool color_dirty, color_force;
	int color_temp, color_bright; /* what the screen has now */
	bool temporary; /* saved off, used until another output works */
	struct wlr_box usable, previous; /* output box minus layer-shell exclusive zones */
	bool vrr_failed;        /* the backend refused adaptive sync, stop asking */
	unsigned tear_frames, tear_rejected; /* tearing page flips done / refused */
	bool tearing_now;       /* last frame was a tearing flip */
	int64_t bare_at;        /* last frame captured without the mouse pointer, ms */
	struct wlr_output_cursor *hidden[4]; /* pointers left out of the frame being drawn */
};

struct xde_layer {
	struct wl_list link; /* xde_server.layers */
	struct xde_server *server;
	struct wlr_layer_surface_v1 *layer_surface;
	struct wlr_scene_layer_surface_v1 *scene;
	struct wl_listener map, unmap, commit, destroy, new_popup;
};

struct xde_toplevel {
	struct wl_list link;
	struct wl_list all_link;
	struct xde_server *server;
	struct wlr_xdg_toplevel *xdg_toplevel;
	struct wlr_xwayland_surface *xw;     /* X11 window instead of xdg (xdg_toplevel NULL) */
	struct wlr_box xw_geo;
	struct wl_listener xw_associate, xw_dissociate, xw_req_configure, xw_req_activate;
	struct wlr_scene_tree *scene_tree;   /* frame root, node.data = this */
	struct wlr_scene_tree *xdg_tree;     /* client surfaces */
	struct wlr_scene_buffer *title;      /* server side title bar */
	struct wlr_scene_rect *border[4];
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	struct wl_listener deco_request_mode, deco_destroy;
	bool ssd, maximized, minimized, fullscreen;
	int ws;                   /* virtual desktop it lives on */
	struct wlr_box fs_saved;  /* frame box before fullscreen */
	struct wlr_output *fs_output;
	int hover_btn, press_btn;
	int title_w;              /* width the title bar was drawn at */
	bool title_active;        /* focus state it was drawn with */
	char *title_text;         /* title it was drawn with */
	uint32_t *icon;           /* 16 x 16, left of the title (deco.c) */
	int drawn_hover, drawn_press;
	bool drawn_max;
	int drawn_snap;
	float drawn_scale;        /* screen scale the title bar was drawn for, 0 = 100% */
	struct wlr_box saved;     /* frame box before maximize or snap */
	int snap;                 /* 0 free, 1 left half, 2 right half, 3..6 quarters TL TR BL BR,
	                             10 top half, 11 bottom half (portrait screens) */
	bool user_moved;          /* the user dragged it: keep fullscreen on that screen */
	bool desk_hidden;         /* minimized by Super+D */
	struct wlr_foreign_toplevel_handle_v1 *ftl;
	struct wl_listener ftl_activate, ftl_minimize, ftl_maximize, ftl_close;
	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wl_listener request_move;
	struct wl_listener request_resize;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
	struct wl_listener request_minimize;
	struct wl_listener set_title;
	struct wl_listener set_app_id;
};

struct xde_popup {
	struct wlr_xdg_popup *xdg_popup;
	struct wl_listener commit;
	struct wl_listener destroy;
};

struct xde_pointer {
	struct wl_list link;
	struct wlr_input_device *dev;
	struct wl_listener destroy;
};

struct xde_keyboard {
	struct wl_list link;
	struct xde_server *server;
	struct wlr_keyboard *wlr_keyboard;
	bool virt; /* virtual keyboards bring their own keymap */

	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
};


/* deco.c */
void deco_init(struct xde_server *server);
void deco_update(struct xde_toplevel *t);
void deco_rescale(struct xde_toplevel *t);
/* tell a new surface the scale it will be shown at, so its first frame is already sharp */
void xde_surface_scale(struct wlr_surface *s, struct wlr_output *o);
void game_init(struct xde_server *server);
void game_config(struct xde_server *server);
void game_output_frame(struct xde_output *output);
/* leave the mouse pointer out of the next frame / put it back */
bool pointer_hide(struct xde_output *o);
void pointer_unhide(struct xde_output *o);
void xde_set_fullscreen(struct xde_toplevel *t, bool on, struct wlr_output *out);
struct wlr_output *xde_primary_output(struct xde_server *server);
void xde_toplevel_request_minimize(struct wl_listener *listener, void *data);
void xwl_save_icon(struct xde_toplevel *t);
struct xde_toplevel *game_fullscreen_on(struct xde_server *server, struct wlr_output *out);
static inline struct wlr_surface *tl_surface(struct xde_toplevel *t) {
	return t->xw ? t->xw->surface : t->xdg_toplevel->base->surface;
}
static inline bool tl_ready(struct xde_toplevel *t) { return t->xw ? t->xw->surface != NULL : t->xdg_toplevel->base->initialized; }
static inline const char *tl_title(struct xde_toplevel *t) { return t->xw ? t->xw->title : t->xdg_toplevel->title; }
static inline const char *tl_app_id(struct xde_toplevel *t) { return t->xw ? t->xw->class : t->xdg_toplevel->app_id; }
static inline struct wlr_box *tl_geo(struct xde_toplevel *t) {
	if (!t->xw) return &t->xdg_toplevel->base->geometry;
	t->xw_geo = (struct wlr_box){ 0, 0, t->xw->width, t->xw->height };
	return &t->xw_geo;
}
void tl_move(struct xde_toplevel *t, int x, int y);
void tl_set_size(struct xde_toplevel *t, int w, int h);
void tl_set_activated(struct xde_toplevel *t, bool on);
void tl_set_maximized(struct xde_toplevel *t, bool on);
void tl_set_fullscreen(struct xde_toplevel *t, bool on);
void tl_set_tiled(struct xde_toplevel *t, uint32_t edges);
void tl_send_close(struct xde_toplevel *t);
void tl_schedule(struct xde_toplevel *t);
void ws_init(struct xde_server *server);
void ws_finish(struct xde_server *server);
void ws_config(struct xde_server *server);
void ws_show(struct xde_toplevel *t);
void ws_ftl(struct xde_toplevel *t);
void ws_outputs(struct xde_server *server);
void ws_switch(struct xde_server *server, int n);
void ws_move(struct xde_toplevel *t, int n);
void ws_step(struct xde_server *server, int d, bool carry);
void idle_init(struct xde_server *server);
void idle_finish(struct xde_server *server);
void idle_config(struct xde_server *server);
void idle_inhibit_update(struct xde_server *server);
void screens_power(struct xde_server *server, bool on);
bool xde_activity(struct xde_server *server);
void color_init(struct xde_server *server);
void color_finish(struct xde_server *server);
void color_config(struct xde_server *server);
bool color_apply(struct xde_output *o);
void color_white(int kelvin, double out[3]);
void color_brightness(struct xde_server *server, int d);
void xde_spawn(const char *cmd);
void xde_cursor(struct xde_server *server, const char *name);
void xde_bar_send(const char *cmd);
void xde_focus_next(struct xde_server *server);
void xde_focus_none(struct xde_server *server);
void pointer_init(struct xde_server *server);
void pointer_seat_init(struct xde_server *server);
void pointer_finish(struct xde_server *server);
void xde_constraint_check(struct xde_server *server);
void xde_drag_motion(struct xde_server *server, uint32_t time, struct wlr_surface *surface, double sx, double sy);
void xde_drag_cancel(struct xde_server *server);
void xde_pointer_move(struct xde_server *server, struct wlr_input_device *dev, uint32_t time,
	double dx, double dy, double udx, double udy);
void xde_pointer_refresh(struct xde_server *server);
void xde_process_motion(struct xde_server *server, uint32_t time);
void shell_init(struct xde_server *server);
void shell_finish(struct xde_server *server);
void xde_child_signals(void);
void xwl_init(struct xde_server *server);
void xwl_finish(struct xde_server *server);
void xwl_cursor(struct xde_server *server); /* the arrow for X programs, after a theme change too */
/* shared with xwl.c (defined in xde.c) */
void xde_toplevel_map(struct wl_listener *listener, void *data);
void xde_toplevel_unmap(struct wl_listener *listener, void *data);
void xde_toplevel_destroy(struct wl_listener *listener, void *data);
void xde_toplevel_request_move(struct wl_listener *listener, void *data);
void xde_toplevel_request_maximize(struct wl_listener *listener, void *data);
void xde_toplevel_request_fullscreen(struct wl_listener *listener, void *data);
void xde_toplevel_set_title(struct wl_listener *listener, void *data);
void xde_toplevel_set_app_id(struct wl_listener *listener, void *data);
void xde_begin_resize(struct xde_toplevel *t, uint32_t edges);
void xde_focus(struct xde_toplevel *t);
static inline bool xde_has_title(const struct xde_toplevel *t) { return t->ssd && !t->fullscreen; }
void deco_set_ssd(struct xde_toplevel *t, bool ssd);
int deco_button_at(struct xde_toplevel *t, double fx, double fy);
/* deco.c: Alt+Tab switcher, drawn on the CPU only while it is open */
void switcher_draw(struct xde_server *server, struct wlr_box *on);
void switcher_hide(struct xde_server *server);
void switcher_forget(struct xde_server *server, struct xde_toplevel *gone);

/* lock.c */
void lock_init(struct xde_server *server);
bool xde_lock_surface(struct wlr_surface *s);
void xde_lock_pointer(struct xde_server *server, uint32_t time);
void xde_lock_layout(struct xde_server *server);
void xde_lock_greeter(struct xde_server *server);
void xde_lock_now(struct xde_server *server);
void xde_kb_enter(struct xde_server *server, struct wlr_surface *surface);
void xde_kb_restore(struct xde_server *server);

/* theme.c */
void theme_load(struct xde_server *server);
void theme_watch(struct xde_server *server);
void xde_input_load(struct xde_server *server);
/* outputs.c: wlr-output-management (Settings > Tela) + saved monitor setup */
void outputs_init(struct xde_server *server);
void outputs_publish(struct xde_server *server);
bool output_modeset(struct xde_output *o, struct wlr_output_state *st, bool test);
bool output_copy_frame(struct xde_output *o, struct wlr_scene_output *so, struct wlr_output_state *st);
void output_copy_finish(struct xde_output *o);
int output_copy_snapshot(struct xde_output *o, int *w, int *h, int *stride, uint32_t *shm_fmt);
/* shotsrv.c: socket for xde-shot to read outputs screencopy cannot */
/* Ctrl+V (Ctrl+Shift+V in terminals) into the focused window, 80 ms from now */
void xde_paste_later(struct xde_server *server);
void shotsrv_init(struct xde_server *server, const char *socket_name);
bool outputs_restore(struct xde_server *server, struct wlr_output *wo, struct wlr_output_state *st,
	int *x, int *y);
void outputs_finish(struct xde_server *server);
/* wallpaper.c: decoded once per change, scaled once per output, never live */
void wallpaper_update(struct xde_server *server, bool reload);
/* layers.c */
void layers_init(struct xde_server *server);
void xde_kb_enter(struct xde_server *server, struct wlr_surface *surface);
/* Give the keyboard back to the focused window (layer surface lost it). */
void xde_kb_restore(struct xde_server *server);
void layers_arrange(struct xde_output *output);
struct xde_output *output_for(struct xde_server *server, struct wlr_output *wo);
/* xde.c */
void xde_refit_maximized(struct xde_output *output);
void xde_toggle_maximize(struct xde_toplevel *t);
void xde_minimize(struct xde_toplevel *t);
void xde_reflow(struct xde_toplevel *t);

#endif
