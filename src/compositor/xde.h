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
#include <sys/stat.h>
#include <wlr/backend.h>
#include <wlr/backend/headless.h>
#include <wlr/backend/multi.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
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
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

#include <pixman.h>
#include <fcft/fcft.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>

#define XDE_TITLE_H 32
#define XDE_BTN_W 46
#define XDE_RADIUS 8
#define XDE_EDGE 6

struct xde_theme {
	char name[64];
	uint32_t title_active, title_inactive, fg_active, fg_inactive;
	uint32_t border_active, border_inactive;
	uint32_t btn_hover, btn_press, close_hover, close_press, close_fg;
	uint32_t desktop, accent;
};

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
	struct wl_listener new_xdg_popup;
	struct wl_list toplevels;

	struct wlr_cursor *cursor;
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
	enum xde_cursor_mode cursor_mode;
	struct xde_toplevel *grabbed_toplevel;
	double grab_x, grab_y;
	struct wlr_box grab_geobox;
	uint32_t resize_edges;

	struct wlr_output_layout *output_layout;
	struct wl_list outputs;
	struct wl_listener new_output;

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
	double press_x, press_y;
	struct wlr_scene_rect *bg;
	struct xde_toplevel *btn_win; /* title bar button being pressed */
	char config_path[512];
	uint32_t last_title_click;
	struct xde_toplevel *last_title_win;
	char ctl_buf[4096];
	size_t ctl_len;
};

struct xde_output {
	struct wl_list link;
	struct xde_server *server;
	struct wlr_output *wlr_output;
	struct wl_listener frame;
	struct wl_listener request_state;
	struct wl_listener destroy;
};

struct xde_toplevel {
	struct wl_list link;
	struct wl_list all_link;
	struct xde_server *server;
	struct wlr_xdg_toplevel *xdg_toplevel;
	struct wlr_scene_tree *scene_tree;   /* frame root, node.data = this */
	struct wlr_scene_tree *xdg_tree;     /* client surfaces */
	struct wlr_scene_buffer *title;      /* server side title bar */
	struct wlr_scene_rect *border[4];
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	struct wl_listener deco_request_mode, deco_destroy;
	bool ssd, maximized, minimized;
	int hover_btn, press_btn;
	int title_w;              /* width the title bar was drawn at */
	bool title_active;        /* focus state it was drawn with */
	char *title_text;         /* title it was drawn with */
	int drawn_hover, drawn_press;
	bool drawn_max;
	struct wlr_box saved;     /* frame box before maximize */
	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wl_listener request_move;
	struct wl_listener request_resize;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
	struct wl_listener set_title;
};

struct xde_popup {
	struct wlr_xdg_popup *xdg_popup;
	struct wl_listener commit;
	struct wl_listener destroy;
};

struct xde_keyboard {
	struct wl_list link;
	struct xde_server *server;
	struct wlr_keyboard *wlr_keyboard;

	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
};


/* deco.c */
void deco_init(struct xde_server *server);
void deco_update(struct xde_toplevel *t);
void deco_set_ssd(struct xde_toplevel *t, bool ssd);
int deco_button_at(struct xde_toplevel *t, double fx, double fy);
/* theme.c */
void theme_load(struct xde_server *server);
void theme_watch(struct xde_server *server);
/* xde.c */
void xde_toggle_maximize(struct xde_toplevel *t);
void xde_minimize(struct xde_toplevel *t);
void xde_reflow(struct xde_toplevel *t);

#endif
