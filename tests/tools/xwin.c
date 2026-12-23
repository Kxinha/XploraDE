#define _DEFAULT_SOURCE
/* Test X11 client that behaves like games and Steam.
 * xde-xwin CLASS TITLE [fs] [icon] [noborder] [size WxH] [pos X,Y] [iconify MS]
 *   fs        _NET_WM_STATE_FULLSCREEN set before map (Proton/SDL games)
 *   icon      a 32x32 red _NET_WM_ICON
 *   noborder  _MOTIF_WM_HINTS with no decorations (Steam, borderless games)
 *   dialog    also a 200x100 child window "TITLE dialog" (WM_TRANSIENT_FOR)
 *   look      mouse look like older X11 games: hidden cursor, grab, warp back to the
 *             center on every move, prints "look DX DY"
 *   iconify   after MS milliseconds send WM_CHANGE_STATE IconicState (XIconifyWindow) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/xcb.h>

static xcb_atom_t atom(xcb_connection_t *c, const char *n) {
	xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, strlen(n), n), NULL);
	xcb_atom_t a = r ? r->atom : 0;
	free(r);
	return a;
}

int main(int argc, char **argv) {
	if (argc < 3) return 2;
	const char *cls = argv[1], *title = argv[2];
	int fs = 0, icon = 0, nob = 0, w = 400, h = 300, x = 0, y = 0, iconify = 0, dialog = 0, look = 0;
	for (int i = 3; i < argc; i++) {
		if (!strcmp(argv[i], "fs")) fs = 1;
		else if (!strcmp(argv[i], "icon")) icon = 1;
		else if (!strcmp(argv[i], "noborder")) nob = 1;
		else if (!strcmp(argv[i], "dialog")) dialog = 1;
		else if (!strcmp(argv[i], "look")) look = 1;
		else if (!strcmp(argv[i], "size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &w, &h);
		else if (!strcmp(argv[i], "pos") && i + 1 < argc) sscanf(argv[++i], "%d,%d", &x, &y);
		else if (!strcmp(argv[i], "iconify") && i + 1 < argc) iconify = atoi(argv[++i]);
	}
	xcb_connection_t *c = xcb_connect(NULL, NULL);
	if (xcb_connection_has_error(c)) return 1;
	xcb_screen_t *s = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
	xcb_window_t win = xcb_generate_id(c);
	uint32_t vals[] = { 0xff3060c0, XCB_EVENT_MASK_EXPOSURE | XCB_EVENT_MASK_STRUCTURE_NOTIFY };
	xcb_create_window(c, XCB_COPY_FROM_PARENT, win, s->root, x, y, w, h, 0,
		XCB_WINDOW_CLASS_INPUT_OUTPUT, s->root_visual, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, vals);
	char wmclass[256];
	int l1 = snprintf(wmclass, sizeof(wmclass), "%s", cls) + 1;
	int l2 = snprintf(wmclass + l1, sizeof(wmclass) - l1, "%s", cls) + 1;
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, win, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 8, l1 + l2, wmclass);
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, win, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, strlen(title), title);
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, win, atom(c, "_NET_WM_NAME"), atom(c, "UTF8_STRING"), 8, strlen(title), title);
	/* position the client asked for: games put themselves at 0,0 */
	uint32_t hints[18] = { 1 | 4 | 8 }; /* USPosition | PPosition | PSize */
	hints[1] = x; hints[2] = y; hints[3] = w; hints[4] = h;
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, win, XCB_ATOM_WM_NORMAL_HINTS, XCB_ATOM_WM_SIZE_HINTS, 32, 18, hints);
	if (fs) {
		xcb_atom_t f = atom(c, "_NET_WM_STATE_FULLSCREEN");
		xcb_change_property(c, XCB_PROP_MODE_REPLACE, win, atom(c, "_NET_WM_STATE"), XCB_ATOM_ATOM, 32, 1, &f);
	}
	if (nob) {
		uint32_t mh[5] = { 2, 0, 0, 0, 0 }; /* flags = decorations, decorations = none */
		xcb_atom_t a = atom(c, "_MOTIF_WM_HINTS");
		xcb_change_property(c, XCB_PROP_MODE_REPLACE, win, a, a, 32, 5, mh);
	}
	if (icon) {
		uint32_t data[2 + 32 * 32];
		data[0] = 32; data[1] = 32;
		for (int i = 0; i < 32 * 32; i++) data[2 + i] = 0xffff0000; /* opaque red */
		xcb_change_property(c, XCB_PROP_MODE_REPLACE, win, atom(c, "_NET_WM_ICON"), XCB_ATOM_CARDINAL, 32, 2 + 32 * 32, data);
	}
	xcb_map_window(c, win);
	xcb_flush(c);
	if (dialog) {
		usleep(600000);
		xcb_window_t d = xcb_generate_id(c);
		char dt[256];
		snprintf(dt, sizeof(dt), "%s dialog", title);
		xcb_create_window(c, XCB_COPY_FROM_PARENT, d, s->root, 0, 0, 200, 100, 0,
			XCB_WINDOW_CLASS_INPUT_OUTPUT, s->root_visual, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, vals);
		xcb_change_property(c, XCB_PROP_MODE_REPLACE, d, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, 8, strlen(dt), dt);
		xcb_change_property(c, XCB_PROP_MODE_REPLACE, d, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, 32, 1, &win);
		xcb_map_window(c, d);
		xcb_flush(c);
	}
	if (iconify) {
		usleep(iconify * 1000);
		xcb_client_message_event_t ev = { .response_type = XCB_CLIENT_MESSAGE, .format = 32,
			.window = win, .type = atom(c, "WM_CHANGE_STATE") };
		ev.data.data32[0] = 3; /* IconicState */
		xcb_send_event(c, 0, s->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
			(const char *)&ev);
		xcb_flush(c);
		printf("iconify sent\n");
		fflush(stdout);
	}
	if (look) {
		usleep(900000); /* the window must be visible for the grab */
		xcb_pixmap_t pm = xcb_generate_id(c);
		xcb_create_pixmap(c, 1, pm, win, 1, 1);
		xcb_gcontext_t gc = xcb_generate_id(c);
		uint32_t zero = 0;
		xcb_create_gc(c, gc, pm, XCB_GC_FOREGROUND, &zero);
		xcb_rectangle_t r = { 0, 0, 1, 1 };
		xcb_poly_fill_rectangle(c, pm, gc, 1, &r);
		xcb_cursor_t cur = xcb_generate_id(c);
		xcb_create_cursor(c, cur, pm, pm, 0, 0, 0, 0, 0, 0, 0, 0);
		xcb_grab_pointer_reply_t *g = xcb_grab_pointer_reply(c, xcb_grab_pointer(c, 1, win,
			XCB_EVENT_MASK_POINTER_MOTION, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, win, cur, XCB_CURRENT_TIME), NULL);
		printf("grab %d\n", g ? g->status : -1);
		free(g);
		xcb_warp_pointer(c, XCB_NONE, win, 0, 0, 0, 0, w / 2, h / 2);
		xcb_flush(c);
		fflush(stdout);
	}
	xcb_generic_event_t *e;
	while ((e = xcb_wait_for_event(c))) {
		xcb_motion_notify_event_t *m = (void *)e;
		if (look && (e->response_type & 0x7f) == XCB_MOTION_NOTIFY && (m->event_x != w / 2 || m->event_y != h / 2)) {
			printf("look %d %d\n", m->event_x - w / 2, m->event_y - h / 2);
			fflush(stdout);
			xcb_warp_pointer(c, XCB_NONE, win, 0, 0, 0, 0, w / 2, h / 2);
			xcb_flush(c);
		}
		free(e);
	}
	return 0;
}
