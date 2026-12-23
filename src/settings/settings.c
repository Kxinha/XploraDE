/* xde-settings: the Xplora DE Settings app, no toolkit. Laid out like KDE's
 * file manager and System Settings: places on the left, flat rows on the right.
 * A normal xdg toplevel (the compositor draws its frame) painted with
 * pixman + fcft. Pages: Sistema > Tela (wlr-output-management), Bluetooth,
 * Rede (NetworkManager), Personalização (theme + wallpaper via xde.conf) and
 * Som (PipeWire). Reuses the bar's D-Bus/PipeWire modules; runs only while
 * open, so the idle session never pays for it. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <png.h>
#include <pwd.h>
#include <math.h>
#include <poll.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include <systemd/sd-bus.h>
#include <fcft/fcft.h>
#include <pixman.h>
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "wlr-output-management-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include <sys/timerfd.h>
#include "../common/paint.h"
#include "../common/hidpi.h"
#include "../common/themefile.h"
#include "../common/image.h"
#include "../common/look.h"
#include "ui.h"
#include "../bar/audio.h"
#include "../bar/net.h"
#include "../bar/bt.h"

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif

enum { P_DISPLAY, P_BT, P_NET, P_PERSO, P_SOUND, P_TASKBAR, P_KEYBOARD, P_MOUSE, P_CLIP, P_DEFAULTS, P_STARTUP, P_POWER, P_ACCOUNT, P_ABOUT, NPAGES };
static const char *page_names[NPAGES] = {
	"Display", "Bluetooth", "Network", "Appearance", "Sound", "Taskbar", "Keyboard",
	"Mouse & touchpad", "Clipboard", "Default apps", "Startup apps", "Power & lock", "User account", "About" };
/* sidebar order; a NULL key starts a group */
static const struct { int page; const char *group; } nav[] = {
	{ -1, "Look" }, { P_PERSO, 0 }, { P_TASKBAR, 0 },
	{ -1, "Hardware" }, { P_DISPLAY, 0 }, { P_SOUND, 0 }, { P_KEYBOARD, 0 }, { P_MOUSE, 0 }, { P_POWER, 0 },
	{ -1, "Connections" }, { P_NET, 0 }, { P_BT, 0 },
	{ -1, "Apps" }, { P_DEFAULTS, 0 }, { P_STARTUP, 0 }, { P_CLIP, 0 },
	{ -1, "System" }, { P_ACCOUNT, 0 }, { P_ABOUT, 0 } };
#define NNAV ((int)(sizeof(nav) / sizeof(nav[0])))
/* what the search field finds besides the names */
static const char *page_words[NPAGES] = {
	"monitor screen resolution refresh rate hz scale rotate orientation arrange night light warm color",
	"pair device headset wireless", "wifi wi-fi ethernet vpn hotspot ip dns internet cable",
	"theme dark white void wallpaper background lock screen picture color", "volume output input microphone mixer speaker headphones",
	"panel bar dock hide transparent pinned virtual desktops workspaces position alignment", "layout repeat shortcuts keys typing",
	"pointer cursor speed acceleration scroll natural tap", "history copy paste", "browser email file manager terminal editor music video pdf",
	"autostart login open", "screen off lock sleep suspend idle energy", "photo picture avatar name",
	"version update upgrade kernel system hardware information author github gitlab processor memory graphics" };
static const char *page_keys[NPAGES] = { "display", "bluetooth", "network", "personalization", "sound", "taskbar",
	"keyboard", "mouse", "clipboard", "defaults", "startup", "power", "accounts", "about" };

#define NAV_W 224
#define HEAD_H 48       /* strip with the search field and the page title */
#define MAXHIT 512
#define MAXHEAD 8
#define MAXMODE 48
#define MAXTHUMB 9
#define TH_W 152
#define TH_H 86

/* hit ids */
enum {
	H_NAV = 100,         /* +page */
	H_THEME = 200,       /* +i */
	H_WALL = 300,        /* +i, 299 none */
	H_HEAD = 400,        /* +i: pick monitor in the diagram */
	H_MODE_PREV = 420, H_MODE_NEXT, H_SCALE = 430 /* +k */, H_ENABLE = 440, H_APPLY = 441, H_IDENTIFY = 442, H_ROTATE,
	H_HZ_PREV, H_HZ_NEXT, H_MAIN,
	H_TB_POS = 800 /* +k */, H_TB_ALIGN = 810 /* +k */, H_TB_SCREENS = 820 /* +k */,
	H_BT_SWITCH = 500, H_BT_DEV = 510,   /* +i */
	H_WIFI_SWITCH = 600, H_AP = 610 /* +i */, H_VPN = 650 /* +i */, H_PW = 670, H_PW_GO = 671,
	H_SLIDER = 700, H_MUTE = 701, H_SINK = 710, /* +i */
	H_FIELD = 900 /* +field */, H_ETH = 910 /* +i */, H_IP_EDIT = 930, H_IP_AUTO, H_IP_MAN, H_IP_SAVE, H_IP_CANCEL,
	H_KB_DELAY_P = 940, H_KB_DELAY_N, H_KB_RATE_P, H_KB_RATE_N, H_KB_LAYOUT = 950 /* +k */,
	H_SC_DEL = 960 /* +i */, H_SC_ADD = 980, H_SC_SAVE, H_SC_CANCEL,
	H_MS_HAND = 1000 /* +k */, H_MS_SPEED_P = 1010, H_MS_SPEED_N, H_MS_ACCEL = 1020 /* +k */,
	H_MS_SCROLL_P = 1030, H_MS_SCROLL_N, H_MS_NATURAL = 1040, H_TP_TAP, H_TP_NATURAL, H_TP_DWT,
	H_CUR_SIZE = 1050 /* +k */, H_CUR_THEME = 1060,
	H_TB_HIDE = 840, H_TB_TRANS, H_TB_OP_M, H_TB_OP_P, H_TB_LOCK,
	H_MIC_SLIDER = 1200, H_MIC_MUTE, H_SRC = 1210 /* +i */, H_APP_SL = 1250 /* +i */, H_APP_MUTE = 1300 /* +i */,
	H_PIN_UP = 1100 /* +i */, H_PIN_DN = 1130 /* +i */, H_PIN_DEL = 1160 /* +i */,
	H_FACE = 1400 /* +i */, H_FACE_BROWSE = 1420, H_FACE_DEL, 
	H_LOCKW = 1431 /* +i, 1430 same as desktop */, H_LOCK_NONE = 1441, H_LOCK_BROWSE,
	H_CL_HIST = 1450, H_CL_IMG, H_CL_PERSIST, H_CL_MAX_M, H_CL_MAX_P, H_CL_CLEAR,
	H_HID_OPEN = 1480, H_HID_GO, H_HID_CANCEL, H_HOT = 1485, H_IP6 = 1490,
	H_KN_AUTO = 1500 /* +i */, H_KN_IP = 1570 /* +i */, H_KN_FORGET = 1640 /* +i */, H_KN_CONN = 1710 /* +i */,
};
/* one line text fields (network IPv4 editor, shortcut editor) */
enum { F_ADDR, F_PREFIX, F_GW, F_DNS, F_SC_KEYS, F_SC_CMD, F_HSSID, F_HPSK, F_HOT_SSID, F_HOT_PSK, F_SEARCH, NFIELDS };

struct buf { struct wl_buffer *wl; uint32_t *px; size_t size; int w, h; bool busy; };

struct mode { struct zwlr_output_mode_v1 *m; int w, h, refresh; bool preferred; };
struct head {
	struct zwlr_output_head_v1 *h;
	char name[32], desc[128], make[64], model[64];
	bool enabled;
	int x, y;
	double scale;
	struct mode modes[MAXMODE];
	int nmodes, cur;
	/* what the user picked, applied with "Apply" */
	int sel_mode;
	double sel_scale;
	bool sel_enabled;
	int transform, sel_transform, px, py;
};
struct thumb { char path[512]; uint32_t *px; };

static struct {
	struct wl_display *dpy;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_pointer *ptr;
	struct wl_keyboard *kbd;
	struct xdg_wm_base *wm;
	struct zxdg_decoration_manager_v1 *decomgr;
	struct zwlr_output_manager_v1 *outmgr;
	uint32_t out_serial;
	struct wl_surface *surf;
	struct xdg_surface *xs;
	struct xdg_toplevel *tl;
	struct buf bufs[2];
	int w, h;
	bool configured, frame_pending, dirty, closed;
	/* look */
	struct xde_theme theme;
	struct fcft_font *font, *font_semi, *font_big, *font_title, *font_small, *font_mono;
	char conf[512], confdir[512];
	const char *datadir;
	/* input */
	double mx, my;
	int hover, page;
	bool dragging;
	struct { int x, y, w, h, id; } hits[MAXHIT];
	int nhits;
	struct xkb_context *xkb;
	struct xkb_keymap *km;
	struct xkb_state *xks;
	/* Personalização */
	char theme_names[3][32];
	struct xde_theme themes[3];
	struct thumb thumbs[MAXTHUMB];
	int nthumbs;
	bool thumbs_loaded;
	char wall[512];
	/* Tela */
	struct head heads[MAXHEAD];
	int nheads, sel_head;
	bool moving_head;
	double diagram_scale, drag_x, drag_y;
	int orig_x, orig_y;
	char status[96];
	/* Identify: wl_outputs by connector name + one overlay per monitor */
	struct zwlr_layer_shell_v1 *ls;
	struct { struct wl_output *o; uint32_t gname; char name[32];
		struct wl_surface *surf; struct zwlr_layer_surface_v1 *lsurf; struct buf buf; } idf[MAXHEAD];
	int nidf, idfd;
	struct fcft_font *font_huge;
	/* Rede: password field under one network */
	int pw_ap;
	char pw[128];
	/* text fields */
	int field;
	char fb[NFIELDS][160];
	/* page scroll */
	int scroll, content_h;
	/* wired */
	struct net_wired_info winfo;
	struct net_ipv4 ipcur;
	bool ipcur_ok;
	bool ip_edit, ip_manual, ip6_off;
	int ip_eth;
	char ip_path[128];     /* profile the IP editor changes */
	bool ip_known;         /* editor opened from Known networks (else the Ethernet card) */
	struct net_wired_info wfinfo;
	bool hid_open;
	char msg[128];
	/* keyboard */
	bool sc_adding;
	/* accounts + lock screen picture */
	uint32_t *face;        /* FACE_PX square or NULL */
	char lockw[512];       /* lock_wallpaper: "" same as desktop, "none" accent, else a path */
	sd_bus *ubus;          /* session bus for the portal file chooser */
	sd_bus_slot *pick_slot;
	int pick_target;       /* H_FACE_BROWSE or H_LOCK_BROWSE */
} S = { .w = 1000, .h = 680, .hover = -1, .pw_ap = -1, .field = -1 };

/* ---------- shm ---------- */

static void buf_release(void *d, struct wl_buffer *b) { ((struct buf *)d)->busy = false; }
static const struct wl_buffer_listener buf_l = { .release = buf_release };

static struct buf *get_buf(int w, int h) {
	for (int i = 0; i < 2; i++) {
		struct buf *x = &S.bufs[i];
		if (x->busy) continue;
		if (x->wl && x->w == w && x->h == h) return x;
		if (x->wl) { wl_buffer_destroy(x->wl); munmap(x->px, x->size); x->wl = NULL; }
		x->size = (size_t)w * h * 4;
		int fd = memfd_create("xde-settings", MFD_CLOEXEC);
		if (fd < 0 || ftruncate(fd, x->size) < 0) { if (fd >= 0) close(fd); return NULL; }
		x->px = mmap(NULL, x->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		struct wl_shm_pool *pool = wl_shm_create_pool(S.shm, fd, x->size);
		x->wl = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
		wl_shm_pool_destroy(pool);
		close(fd);
		wl_buffer_add_listener(x->wl, &buf_l, x);
		x->w = w;
		x->h = h;
		return x;
	}
	return NULL;
}

/* ---------- small widgets ---------- */

static void hit(int x, int y, int w, int h, int id) {
	if (S.nhits == MAXHIT) return;
	S.hits[S.nhits].x = x; S.hits[S.nhits].y = y; S.hits[S.nhits].w = w;
	S.hits[S.nhits].h = h; S.hits[S.nhits++].id = id;
}
static int hit_at(double x, double y) {
	for (int i = S.nhits - 1; i >= 0; i--)
		if (x >= S.hits[i].x && x < S.hits[i].x + S.hits[i].w &&
				y >= S.hits[i].y && y < S.hits[i].y + S.hits[i].h) return S.hits[i].id;
	return -1;
}
static int asc(struct fcft_font *f) { return f ? f->ascent : 10; }
static int text(struct canvas *c, struct fcft_font *f, const char *s, int x, int cy, int maxx, uint32_t col) {
	/* cy = vertical center of the line */
	return paint_text(c, f, s, x, cy + asc(f) / 2 - 1, maxx, col);
}
/* a group of rows: no box, just the line that ends it */
static void card(struct canvas *c, int x, int y, int w, int h) {
	paint_fill(c, x, y + h - 1, w, 1, premul(S.theme.menu_field_border, 1));
}
static void toggle(struct canvas *c, int x, int y, bool on, bool hover) {
	look_switch(c, x, y, &S.theme, on, hover);
}
static void button(struct canvas *c, int x, int y, int w, const char *label, bool primary, int id) {
	look_button(c, x, y, w, 32, &S.theme, S.hover == id, primary);
	hit(x, y, w, 32, id);
	if (!strcmp(label, "^") || !strcmp(label, "v")) { /* move up, move down */
		look_chevron(c, x + w / 2.0f, y + 16, 4, *label == '^' ? -1 : 1, 1.4f, S.theme.bar_fg);
		return;
	}
	int lw = paint_text_width(S.font, label);
	text(c, S.font, label, x + (w - lw) / 2, y + 16, x + w, S.theme.bar_fg);
}
static void radio(struct canvas *c, float cx, float cy, bool on) {
	look_radio(c, cx, cy, &S.theme, on);
}

/* nav glyphs, 16x16 at x,y */
static void glyph(struct canvas *c, int page, float x, float y, uint32_t col) {
	switch (page) {
	case P_DISPLAY:
		paint_rrect(c, x, y + 1, 16, 11, 1.5f, col);
		paint_rrect(c, x + 1.5f, y + 2.5f, 13, 8, 1, S.theme.menu_bg);
		paint_fill(c, (int)x + 4, (int)y + 14, 8, 1, premul(col, 1));
		break;
	case P_BT:
		paint_line(c, x + 7, y, x + 7, y + 16, 1.3f, col);
		paint_line(c, x + 7, y, x + 12, y + 4, 1.3f, col);
		paint_line(c, x + 12, y + 4, x + 2, y + 12, 1.3f, col);
		paint_line(c, x + 7, y + 16, x + 12, y + 12, 1.3f, col);
		paint_line(c, x + 12, y + 12, x + 2, y + 4, 1.3f, col);
		break;
	case P_NET:
		for (int w = 0; w < 3; w++) {
			float r = 4.0f + w * 3.5f;
			for (int s = 0; s < 8; s++) {
				float a0 = -2.36f + s * 1.57f / 8, a1 = a0 + 1.57f / 8;
				paint_line(c, x + 8 + r * cosf(a0), y + 14 + r * sinf(a0), x + 8 + r * cosf(a1),
					y + 14 + r * sinf(a1), 1.3f, col);
			}
		}
		paint_rrect(c, x + 6.5f, y + 12.5f, 3, 3, 1.5f, col);
		break;
	case P_PERSO: /* brush */
		paint_line(c, x + 14, y + 1, x + 6, y + 9, 2.2f, col);
		paint_rrect(c, x + 1, y + 9, 7, 6, 3, col);
		break;
	case P_SOUND:
		paint_fill(c, (int)x, (int)y + 5, 4, 6, premul(col, 1));
		paint_line(c, x + 4, y + 5, x + 9, y + 1, 1.3f, col);
		paint_line(c, x + 4, y + 11, x + 9, y + 15, 1.3f, col);
		paint_line(c, x + 9, y + 1, x + 9, y + 15, 1.3f, col);
		for (int s = 0; s < 6; s++) {
			float a0 = -0.8f + s * 1.6f / 6, a1 = a0 + 1.6f / 6;
			paint_line(c, x + 9 + 5 * cosf(a0), y + 8 + 5 * sinf(a0), x + 9 + 5 * cosf(a1),
				y + 8 + 5 * sinf(a1), 1.2f, col);
		}
		break;
	case P_MOUSE: /* mouse: rounded body + wheel */
		paint_rrect(c, x + 3, y, 10, 16, 5, col);
		paint_rrect(c, x + 4.3f, y + 1.3f, 7.4f, 13.4f, 3.8f, S.theme.menu_bg);
		paint_fill(c, (int)x + 7, (int)y + 3, 2, 4, premul(col, 1));
		break;
	case P_KEYBOARD: /* keyboard: outline + key dots + space bar */
		paint_rrect(c, x, y + 3, 16, 11, 2, col);
		paint_rrect(c, x + 1.3f, y + 4.3f, 13.4f, 8.4f, 1.2f, S.theme.menu_bg);
		for (int k = 0; k < 4; k++) paint_fill(c, (int)x + 3 + k * 3, (int)y + 6, 2, 1, premul(col, 1));
		paint_fill(c, (int)x + 5, (int)y + 10, 6, 1, premul(col, 1));
		break;
	case P_CLIP: /* clipboard: board + clip */
		paint_rrect(c, x + 2, y + 2, 12, 14, 2, col);
		paint_rrect(c, x + 3.3f, y + 3.3f, 9.4f, 11.4f, 1.2f, S.theme.menu_bg);
		paint_rrect(c, x + 5, y, 6, 4, 1.5f, col);
		paint_fill(c, (int)x + 5, (int)y + 8, 6, 1, premul(col, 1));
		paint_fill(c, (int)x + 5, (int)y + 11, 4, 1, premul(col, 1));
		break;
	case P_DEFAULTS: /* four tiles, one picked */
		for (int k = 0; k < 4; k++) {
			float tx = x + (k & 1) * 9, ty = y + 1 + (k >> 1) * 8;
			paint_rrect(c, tx, ty, 7, 6, 1.5f, col);
			if (k) paint_rrect(c, tx + 1.2f, ty + 1.2f, 4.6f, 3.6f, 0.6f, S.theme.menu_bg);
		}
		break;
	case P_STARTUP: /* arrow up from a base */
		paint_line(c, x + 8, y + 1, x + 8, y + 11, 1.4f, col);
		paint_line(c, x + 8, y + 1, x + 4, y + 5, 1.4f, col);
		paint_line(c, x + 8, y + 1, x + 12, y + 5, 1.4f, col);
		paint_line(c, x + 2, y + 15, x + 14, y + 15, 1.4f, col);
		break;
	case P_POWER: /* ring with a gap and a bar */
		for (int s = 0; s < 12; s++) {
			float a0 = -0.95f + s * 5.04f / 12, a1 = a0 + 5.04f / 12;
			paint_line(c, x + 8 + 6.5f * cosf(a0), y + 9 + 6.5f * sinf(a0), x + 8 + 6.5f * cosf(a1),
				y + 9 + 6.5f * sinf(a1), 1.4f, col);
		}
		paint_line(c, x + 8, y, x + 8, y + 7, 1.4f, col);
		break;
	case P_ACCOUNT: /* person: head + shoulders */
		paint_rrect(c, x + 4.5f, y, 7, 7, 3.5f, col);
		paint_rrect(c, x + 1, y + 9, 14, 7, 4, col);
		paint_rrect(c, x + 2.3f, y + 10.3f, 11.4f, 5.7f, 3, S.theme.menu_bg);
		break;
	case P_ABOUT: /* i in a ring */
		paint_rrect(c, x, y, 16, 16, 8, col);
		paint_rrect(c, x + 1.3f, y + 1.3f, 13.4f, 13.4f, 6.7f, S.theme.menu_bg);
		paint_fill(c, (int)x + 7, (int)y + 4, 2, 2, premul(col, 1));
		paint_fill(c, (int)x + 7, (int)y + 7, 2, 5, premul(col, 1));
		break;
	case P_TASKBAR: /* screen with a bar along the bottom */
		paint_rrect(c, x, y + 1, 16, 13, 1.5f, col);
		paint_rrect(c, x + 1.5f, y + 2.5f, 13, 7, 1, S.theme.menu_bg);
		break;
	}
}

/* ---------- Personalização ---------- */

static bool is_image(const char *n) {
	const char *e = strrchr(n, '.');
	return e && (!strcasecmp(e, ".png") || !strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg"));
}
static int path_cmp(const void *a, const void *b) {
	return strcmp(((const struct thumb *)a)->path, ((const struct thumb *)b)->path);
}
static void scan_dir(const char *dir, int depth) {
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) && S.nthumbs < MAXTHUMB) {
		if (e->d_name[0] == '.') continue;
		char p[512];
		snprintf(p, sizeof(p), "%s/%s", dir, e->d_name);
		struct stat st;
		if (stat(p, &st) < 0) continue;
		if (S_ISDIR(st.st_mode) && depth > 0) scan_dir(p, depth - 1);
		else if (S_ISREG(st.st_mode) && is_image(e->d_name))
			snprintf(S.thumbs[S.nthumbs++].path, 512, "%s", p);
	}
	closedir(d);
}
/* scale to W x H (cover, centered crop) into opaque ARGB */
static uint32_t *cover(uint32_t *src, int iw, int ih, int W, int H) {
	uint32_t *dst = malloc((size_t)W * H * 4);
	if (!dst) return NULL;
	pixman_image_t *si = pixman_image_create_bits(PIXMAN_x8r8g8b8, iw, ih, src, iw * 4);
	pixman_image_t *di = pixman_image_create_bits(PIXMAN_x8r8g8b8, W, H, dst, W * 4);
	double k = fmax((double)W / iw, (double)H / ih);
	pixman_transform_t t;
	pixman_transform_init_scale(&t, pixman_double_to_fixed(1 / k), pixman_double_to_fixed(1 / k));
	pixman_transform_translate(&t, NULL, pixman_double_to_fixed((iw * k - W) / 2 / k),
		pixman_double_to_fixed((ih * k - H) / 2 / k));
	pixman_image_set_transform(si, &t);
	pixman_image_set_filter(si, PIXMAN_FILTER_GOOD, NULL, 0);
	pixman_image_composite32(PIXMAN_OP_SRC, si, NULL, di, 0, 0, 0, 0, 0, 0, W, H);
	pixman_image_unref(si);
	pixman_image_unref(di);
	for (int i = 0; i < W * H; i++) dst[i] |= 0xff000000;
	return dst;
}
/* scale to TH_W x TH_H (cover) into ARGB, then drop the decoded original */
static uint32_t *make_thumb(const char *path) {
	int iw, ih;
	uint32_t *src = image_load(path, &iw, &ih, TH_H);
	if (!src) return NULL;
	uint32_t *dst = cover(src, iw, ih, TH_W, TH_H);
	free(src);
	return dst;
}
static void load_thumbs(void) {
	if (S.thumbs_loaded) return;
	S.thumbs_loaded = true;
	const char *home = getenv("HOME");
	char p[512];
	/* XDG pictures dir names (pt-BR and English) + the system backgrounds */
	const char *sub[] = { "Imagens/Papéis de parede", "Pictures/Wallpapers", "Imagens", "Pictures" };
	for (int i = 0; i < 4 && home; i++) { snprintf(p, sizeof(p), "%s/%s", home, sub[i]); scan_dir(p, 0); }
	scan_dir("/usr/share/backgrounds", 2);
	qsort(S.thumbs, S.nthumbs, sizeof(*S.thumbs), path_cmp);
	for (int i = 0; i < S.nthumbs; i++) S.thumbs[i].px = make_thumb(S.thumbs[i].path);
}

static void load_look(void) {
	themefile_load(&S.theme, S.conf, S.datadir);
	themefile_conf_get(S.conf, "wallpaper", S.wall, sizeof(S.wall), "");
	themefile_conf_get(S.conf, "lock_wallpaper", S.lockw, sizeof(S.lockw), "");
}

/* frame around a picture: the chosen one, or the one under the pointer */
static void pick_frame(struct canvas *c, int x, int y, int w, int h, bool sel, bool hover) {
	if (sel) paint_rrect(c, x - 3, y - 3, w + 6, h + 6, LOOK_R + 2, S.theme.accent);
	else if (hover) paint_rrect(c, x - 2, y - 2, w + 4, h + 4, LOOK_R + 1, S.theme.bar_fg2);
	if (sel || hover) paint_rrect(c, x - 1, y - 1, w + 2, h + 2, LOOK_R, S.theme.menu_field);
}
static void draw_theme_card(struct canvas *c, int x, int y, int i) {
	const struct xde_theme *t = &S.themes[i];
	static const char *labels[] = { "Dark", "White", "Void" };
	int w = 180, h = 112;
	pick_frame(c, x, y, w, h, !strcmp(S.theme.name, S.theme_names[i]), S.hover == H_THEME + i);
	paint_rrect(c, x, y, w, h, LOOK_R, t->border_inactive);
	paint_rrect(c, x + 1, y + 1, w - 2, h - 2, LOOK_R - 1, t->desktop);
	/* a tiny window (title, places, files) and a taskbar in that theme's colors */
	paint_rrect(c, x + 24, y + 12, 132, 74, 4, t->border_active);
	paint_rrect(c, x + 25, y + 13, 130, 72, 3, t->menu_field);
	paint_rrect(c, x + 25, y + 13, 130, 13, 3, t->title_active);
	paint_fill(c, x + 25, y + 20, 130, 6, premul(t->title_active, 1));
	paint_fill(c, x + 72, y + 18, 36, 3, premul(t->fg_active, 0.8f));
	for (int k = 0; k < 3; k++) paint_dot(c, x + 134 + k * 7, y + 19.5f, 1.8f, t->fg_active);
	paint_fill(c, x + 25, y + 26, 38, 58, premul(t->menu_bg, 1));
	look_sel(c, x + 27, y + 38, 34, 10, t);
	for (int k = 0; k < 4; k++) paint_fill(c, x + 31, y + 32 + k * 11, 22, 2, premul(t->bar_fg2, 1));
	for (int k = 0; k < 6; k++) paint_rrect(c, x + 73 + k % 3 * 27, y + 34 + k / 3 * 25, 18, 14, 2, k == 1 ? t->accent : t->btn_border);
	paint_fill(c, x + 1, y + h - 15, w - 2, 1, premul(t->bar_border, 1));
	paint_fill(c, x + 1, y + h - 14, w - 2, 13, premul(t->bar_bg, 1));
	for (int k = 0; k < 3; k++) paint_rrect(c, x + 7 + k * 14, y + h - 11, 8, 8, 2, k ? t->bar_fg2 : t->accent);
	paint_fill(c, x + 18, y + h - 15, 14, 2, premul(t->accent, 1));
	hit(x, y, w, h, H_THEME + i);
	text(c, S.font, labels[i], x, y + h + 16, x + w, S.theme.bar_fg);
}

static int page_lockpic(struct canvas *c, int x0, int y, int cw);
static void draw_thumb(struct canvas *c, int tx, int ty, const uint32_t *px);
static void avatar(struct canvas *c, int cx, int cy, int r, uint32_t bg);
static const char *me(void);
static int page_perso(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	card(c, x0, y, cw, 212);
	text(c, S.font_semi, "Theme", x0 + 20, y + 26, x0 + cw, t->bar_fg);
	text(c, S.font_small, "Colors of windows, taskbar and menus", x0 + 20, y + 46, x0 + cw, t->bar_fg2);
	for (int i = 0; i < 3; i++) draw_theme_card(c, x0 + 20 + i * 200, y + 62, i);
	y += 212 + 12;
	load_thumbs();
	int cols = (cw - 40 + 12) / (TH_W + 12);
	if (cols < 1) cols = 1;
	int n = S.nthumbs + 1, rows = (n + cols - 1) / cols;
	int ch = 72 + rows * (TH_H + 12) + 8;
	card(c, x0, y, cw, ch);
	text(c, S.font_semi, "Background", x0 + 20, y + 26, x0 + cw, t->bar_fg);
	text(c, S.font_small, S.nthumbs ? "Images from Pictures and /usr/share/backgrounds" :
		"Put images in Pictures or /usr/share/backgrounds", x0 + 20, y + 46, x0 + cw, t->bar_fg2);
	for (int i = 0; i < n; i++) {
		int tx = x0 + 20 + (i % cols) * (TH_W + 12), ty = y + 64 + (i / cols) * (TH_H + 12);
		bool none = i == 0;
		const struct thumb *th = none ? NULL : &S.thumbs[i - 1];
		bool sel = none ? !S.wall[0] : !strcmp(S.wall, th->path);
		int id = none ? H_WALL - 1 : H_WALL + i - 1;
		pick_frame(c, tx, ty, TH_W, TH_H, sel, S.hover == id);
		if (none || !th->px) {
			paint_rrect(c, tx, ty, TH_W, TH_H, 4, t->desktop);
			const char *l = none ? "Solid color" : "?";
			int lw = paint_text_width(S.font, l);
			text(c, S.font, l, tx + (TH_W - lw) / 2, ty + TH_H / 2, tx + TH_W, t->bar_fg);
		} else {
			paint_image(c, tx, ty, TH_W, TH_H, th->px, TH_W, TH_H);
		}
		hit(tx, ty, TH_W, TH_H, id);
	}
	return page_lockpic(c, x0, y + ch + 12, cw);
}

/* ---------- Tela ---------- */

static void head_reset_sel(struct head *h) {
	h->sel_mode = h->cur;
	h->sel_scale = h->scale;
	h->sel_enabled = h->enabled;
	h->sel_transform = h->transform;
	h->px = h->x;
	h->py = h->y;
	if (h->sel_mode < 0 && h->nmodes) {
		h->sel_mode = 0;
		for (int i = 0; i < h->nmodes; i++) if (h->modes[i].preferred) h->sel_mode = i;
	}
}

static int extent(const struct head *h, bool vertical) {
	bool height = vertical ^ (h->sel_transform & 1);
	const struct mode *m = h->sel_mode >= 0 ? &h->modes[h->sel_mode] : NULL;
	int pixels = height ? (m ? m->h : 1080) : (m ? m->w : 1920);
	return fmax(1, pixels / h->sel_scale);
}

/* Build a connected desktop. Place the dragged tile last so it snaps to an
 * exposed edge, never on top of another monitor. Keep existing offsets when
 * they still fit, including vertical stacks and staggered rows. */
static void arrange_heads(int dragged) {
	bool placed[MAXHEAD] = {0};
	int count = 0;
	for (int i = 0; i < S.nheads; i++) if (S.heads[i].sel_enabled) count++;
	for (int n = 0; n < count; n++) {
		double best = HUGE_VAL;
		int pick = -1, bx = 0, by = 0;
		for (int i = 0; i < S.nheads; i++) {
			struct head *h = &S.heads[i];
			if (placed[i] || !h->sel_enabled || (i == dragged && n + 1 < count)) continue;
			if (!n) { pick = i; bx = h->px; by = h->py; break; }
			int w = extent(h, false), ht = extent(h, true);
			for (int j = 0; j < S.nheads; j++) {
				if (!placed[j]) continue;
				struct head *a = &S.heads[j];
				int l = a->px, t = a->py, r = l + extent(a, false), b = t + extent(a, true);
				int xs[] = { l, r - w, (l + r - w) / 2, h->px };
				int ys[] = { t, b - ht, (t + b - ht) / 2, h->py };
				for (int side = 0; side < 4; side++) for (int k = 0; k < 4; k++) {
					int x = side < 2 ? (side ? r : l - w) : xs[k];
					int y = side < 2 ? ys[k] : (side == 2 ? t - ht : b);
					if (side < 2 ? (y >= b || y + ht <= t) : (x >= r || x + w <= l)) continue;
					double dx = x - h->px, dy = y - h->py;
					double score = dx * dx + dy * dy;
					if (k == 3 && i == dragged) score += 6400;
					if (score >= best) continue;
					bool clash = false;
					for (int m = 0; m < S.nheads; m++) if (placed[m]) {
						struct head *o = &S.heads[m];
						if (x < o->px + extent(o, false) && x + w > o->px &&
								y < o->py + extent(o, true) && y + ht > o->py) clash = true;
					}
					if (!clash) { pick = i; bx = x; by = y; best = score; }
				}
			}
		}
		if (pick < 0) return;
		placed[pick] = true;
		S.heads[pick].px = bx;
		S.heads[pick].py = by;
	}
	int left = INT32_MAX, top = INT32_MAX, right = INT32_MIN;
	for (int i = 0; i < S.nheads; i++) if (placed[i]) {
		struct head *h = &S.heads[i];
		left = fmin(left, h->px);
		top = fmin(top, h->py);
		right = fmax(right, h->px + extent(h, false));
	}
	if (!count) left = top = right = 0;
	for (int i = 0; i < S.nheads; i++) {
		struct head *h = &S.heads[i];
		if (!placed[i]) { h->px = right; h->py = top; right += extent(h, false); }
		h->px -= left;
		h->py -= top;
	}
}

static int page_taskbar(struct canvas *c, int x0, int y, int cw);
static int page_keyboard(struct canvas *c, int x0, int y, int cw);
static int page_mouse(struct canvas *c, int x0, int y, int cw);
static int page_clip(struct canvas *c, int x0, int y, int cw);
static int page_account(struct canvas *c, int x0, int y, int cw);
static bool mouse_click(int id);
static int choice_row(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub,
	const char **opts, int n, int cur, int id0);
static const double scales[] = { 1.0, 1.25, 1.5, 1.75, 2.0 };

static int page_display(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	if (!S.outmgr || !S.nheads) {
		card(c, x0, y, cw, 64);
		text(c, S.font, "The compositor reported no displays.", x0 + 20, y + 32, x0 + cw, t->bar_fg2);
		return y + 64;
	}
	/* diagram: monitors as numbered tiles at their real arrangement */
	int minx = 1 << 30, miny = 1 << 30, maxx = -(1 << 30), maxy = -(1 << 30);
	for (int i = 0; i < S.nheads; i++) {
		struct head *h = &S.heads[i];
		int w = extent(h, false), hh = extent(h, true);
		if (h->px < minx) minx = h->px;
		if (h->py < miny) miny = h->py;
		if (h->px + w > maxx) maxx = h->px + w;
		if (h->py + hh > maxy) maxy = h->py + hh;
	}
	int dh = S.h >= 600 ? 200 : S.h - 400;
	card(c, x0, y, cw, dh);
	/* leave the right side free for the Identify button */
	double k = fmin((cw - 156.0) / fmax(1, maxx - minx), (dh - 36.0) / fmax(1, maxy - miny));
	if (!S.moving_head) S.diagram_scale = k;
	int ox = x0 + (cw - 120 - (int)((maxx - minx) * k)) / 2, oy = y + 8 + (dh - 36 - (int)((maxy - miny) * k)) / 2;
	text(c, S.font_small, "Drag displays to arrange", x0 + 16, y + dh - 16, x0 + cw - 114, t->bar_fg2);
	for (int i = 0; i < S.nheads; i++) {
		struct head *h = &S.heads[i];
		int w = extent(h, false), hh = extent(h, true);
		int rx = ox + (int)((h->px - minx) * k) + 3, ry = oy + (int)((h->py - miny) * k) + 3;
		int rw = (int)(w * k) - 6, rh = (int)(hh * k) - 6;
		if (rw < 6) rw = 6;
		if (rh < 6) rh = 6;
		bool sel = i == S.sel_head;
		look_button(c, rx, ry, rw, rh, t, S.hover == H_HEAD + i, sel);
		char num[8];
		snprintf(num, sizeof(num), "%d", i + 1);
		int nw = paint_text_width(S.font_title, num);
		bool roomy = rh >= 56 && rw > 52;
		text(c, S.font_title, num, rx + (rw - nw) / 2, ry + rh / 2 + (roomy ? 2 : 10), rx + rw, t->bar_fg);
		if (roomy) {
			/* connector under the number: tells HDMI-A-1 from DP-2 at a glance */
			int cw2 = paint_text_width(S.font_small, h->name);
			text(c, S.font_small, h->name, rx + (rw - (cw2 < rw - 8 ? cw2 : rw - 8)) / 2, ry + rh / 2 + 22, rx + rw - 4, t->bar_fg2);
		}
		hit(rx, ry, rw, rh, H_HEAD + i);
	}
	/* Identify: big numbers on every monitor for 3 s */
	{
		int bw = 96, bx = x0 + cw - bw - 12, by = y + dh - 40;
		look_button(c, bx, by, bw, 30, t, S.hover == H_IDENTIFY, false);
		int iw = paint_text_width(S.font, "Identify");
		text(c, S.font, "Identify", bx + (bw - iw) / 2, by + 15, bx + bw, t->bar_fg);
		hit(bx, by, bw, 30, H_IDENTIFY);
	}
	y += dh + 12;
	struct head *h = &S.heads[S.sel_head];
	char line[256], who[160];
	if (h->make[0] || h->model[0])
		snprintf(who, sizeof(who), "%s%s%s", h->make, h->make[0] && h->model[0] ? " " : "", h->model);
	else snprintf(who, sizeof(who), "%s", h->desc[0] ? h->desc : h->name);
	snprintf(line, sizeof(line), "Display %d: %s", S.sel_head + 1, who);
	text(c, S.font_semi, line, x0 + 4, y + 14, x0 + cw - 230, t->bar_fg);
	{
		/* main display: taskbar target when it is shown on one screen only */
		char prim[64];
		themefile_conf_get(S.conf, "primary", prim, sizeof(prim), "");
		bool is_main = prim[0] ? !strcmp(prim, h->name) : (h->x == 0 && h->y == 0);
		if (is_main) {
			const char *l = "Main display";
			int lw = paint_text_width(S.font, l);
			float cx = x0 + cw - lw - 34, cy = y + 16; /* check mark */
			paint_line(c, cx - 5, cy, cx - 1.5f, cy + 4, 1.6f, t->link);
			paint_line(c, cx - 1.5f, cy + 4, cx + 5, cy - 4, 1.6f, t->link);
			text(c, S.font, l, x0 + cw - lw - 20, y + 16, x0 + cw, t->bar_fg);
		} else button(c, x0 + cw - 220, y, 220, "Make this my main display", false, H_MAIN);
	}
	{
		struct mode *cm = h->cur >= 0 ? &h->modes[h->cur] : NULL;
		char sub[160];
		char hz[24] = "";
		if (cm && cm->refresh > 0) snprintf(hz, sizeof(hz), "  ·  %.0f Hz", cm->refresh / 1000.0);
		if (cm) snprintf(sub, sizeof(sub), "Connected to %s  ·  %d × %d%s%s", h->name, cm->w, cm->h,
			hz, h->sel_enabled ? "" : "  ·  Off");
		else snprintf(sub, sizeof(sub), "Connected to %s%s", h->name, h->enabled ? "" : "  ·  Off");
		text(c, S.font_small, sub, x0 + 4, y + 34, x0 + cw, t->bar_fg2);
	}
	y += 52;
	/* rows: use this display, resolution, scale */
	int rh = 64;
	card(c, x0, y, cw, rh * 3);
	text(c, S.font, "Use this display", x0 + 20, y + rh / 2, x0 + cw, t->bar_fg);
	static const char *orient[] = { "Landscape  0°", "Portrait  90°", "Landscape  180°", "Portrait  270°" };
	if (cw >= 540) text(c, S.font_small, "Orientation", x0 + cw - 332, y + 32, x0 + cw - 242, t->bar_fg2);
	button(c, x0 + cw - 236, y + 16, 150, orient[h->sel_transform & 3], false, H_ROTATE);
	toggle(c, x0 + cw - 60, y + rh / 2 - 10, h->sel_enabled, S.hover == H_ENABLE);
	hit(x0 + cw - 64, y + rh / 2 - 14, 48, 28, H_ENABLE);
	paint_fill(c, x0 + 1, y + rh, cw - 2, 1, premul(t->menu_field_border, 1));
	int ry = y + rh;
	text(c, S.font, "Resolution and refresh rate", x0 + 20, ry + rh / 2, x0 + cw - 400, t->bar_fg);
	if (h->sel_mode >= 0) {
		struct mode *m = &h->modes[h->sel_mode];
		bool pref_size = false;
		for (int i = 0; i < h->nmodes; i++)
			if (h->modes[i].preferred && h->modes[i].w == m->w && h->modes[i].h == m->h) pref_size = true;
		char hz[32];
		snprintf(line, sizeof(line), "%d × %d%s", m->w, m->h, pref_size ? " (Recommended)" : "");
		if (m->refresh > 0) snprintf(hz, sizeof(hz), "%.2f Hz", m->refresh / 1000.0);
		else snprintf(hz, sizeof(hz), "Auto");
		/* two steppers: size (‹ ›) and, for that size, refresh rate (‹ ›) */
		struct { int x, w, prev, next; const char *s; } st[2] = {
			{ x0 + cw - 20 - 150 - 10 - 250, 250, H_MODE_PREV, H_MODE_NEXT, line },
			{ x0 + cw - 20 - 150, 150, H_HZ_PREV, H_HZ_NEXT, hz } };
		for (int k = 0; k < 2; k++) {
			int bx = st[k].x, bw = st[k].w;
			look_button(c, bx, ry + 16, bw, 32, t, false, false);
			int tw = paint_text_width(S.font, st[k].s);
			text(c, S.font, st[k].s, bx + (bw - tw) / 2, ry + 32, bx + bw - 34, t->bar_fg);
			for (int sd = 0; sd < 2; sd++) {
				int ax = sd ? bx + bw - 34 : bx + 2, id = sd ? st[k].next : st[k].prev;
				if (S.hover == id) look_hover(c, ax, ry + 18, 32, 28, t);
				look_chevron(c, ax + 16, ry + 32, 5, sd ? 2 : -2, 1.4f, t->bar_fg);
				hit(ax, ry + 16, 32, 32, id);
			}
		}
	}
	paint_fill(c, x0 + 1, ry + rh, cw - 2, 1, premul(t->menu_field_border, 1));
	ry += rh;
	text(c, S.font, "Scale", x0 + 20, ry + rh / 2, x0 + cw, t->bar_fg);
	int sx = x0 + cw - 20 - 5 * 64;
	for (int s = 0; s < 5; s++) {
		bool on = fabs(h->sel_scale - scales[s]) < 0.01;
		int bx = sx + s * 64;
		look_button(c, bx, ry + 16, 60, 32, t, S.hover == H_SCALE + s && !on, on);
		char l[8];
		snprintf(l, sizeof(l), "%d%%", (int)(scales[s] * 100 + 0.5));
		int lw = paint_text_width(S.font, l);
		text(c, S.font, l, bx + (60 - lw) / 2, ry + 32, bx + 60, t->bar_fg);
		hit(bx, ry + 16, 60, 32, H_SCALE + s);
	}
	y += rh * 3 + 16;
	button(c, x0 + cw - 120, y, 120, "Apply", true, H_APPLY);
	if (S.status[0]) text(c, S.font, S.status, x0 + 4, y + 16, x0 + cw - 140, t->bar_fg2);
	return night_card(c, x0, y + 60, cw);
}

/* output-management listeners */
static struct head *head_of(struct zwlr_output_head_v1 *h) {
	for (int i = 0; i < S.nheads; i++) if (S.heads[i].h == h) return &S.heads[i];
	return NULL;
}
static void m_size(void *d, struct zwlr_output_mode_v1 *m, int32_t w, int32_t h) {
	struct mode *x = d; x->w = w; x->h = h;
}
static void m_refresh(void *d, struct zwlr_output_mode_v1 *m, int32_t r) { ((struct mode *)d)->refresh = r; }
static void m_pref(void *d, struct zwlr_output_mode_v1 *m) { ((struct mode *)d)->preferred = true; }
static void m_fin(void *d, struct zwlr_output_mode_v1 *m) {}
static const struct zwlr_output_mode_v1_listener mode_l = {
	.size = m_size, .refresh = m_refresh, .preferred = m_pref, .finished = m_fin };

static void h_name(void *d, struct zwlr_output_head_v1 *h, const char *n) {
	struct head *x = head_of(h); if (x) snprintf(x->name, sizeof(x->name), "%s", n);
}
static void h_desc(void *d, struct zwlr_output_head_v1 *h, const char *n) {
	struct head *x = head_of(h); if (x) snprintf(x->desc, sizeof(x->desc), "%s", n);
}
static void h_phys(void *d, struct zwlr_output_head_v1 *h, int32_t w, int32_t hh) {}
static void h_mode(void *d, struct zwlr_output_head_v1 *h, struct zwlr_output_mode_v1 *m) {
	struct head *x = head_of(h);
	if (!x || x->nmodes == MAXMODE) { zwlr_output_mode_v1_destroy(m); return; }
	struct mode *md = &x->modes[x->nmodes++];
	*md = (struct mode){ .m = m };
	zwlr_output_mode_v1_add_listener(m, &mode_l, md);
}
static void h_enabled(void *d, struct zwlr_output_head_v1 *h, int32_t e) {
	struct head *x = head_of(h); if (x) x->enabled = e;
}
static void h_cur(void *d, struct zwlr_output_head_v1 *h, struct zwlr_output_mode_v1 *m) {
	struct head *x = head_of(h);
	if (x) for (int i = 0; i < x->nmodes; i++) if (x->modes[i].m == m) x->cur = i;
}
static void h_pos(void *d, struct zwlr_output_head_v1 *h, int32_t px, int32_t py) {
	struct head *x = head_of(h); if (x) { x->x = px; x->y = py; }
}
static void h_tr(void *d, struct zwlr_output_head_v1 *h, int32_t t) {
	struct head *x = head_of(h); if (x) x->transform = t;
}
static void h_scale(void *d, struct zwlr_output_head_v1 *h, wl_fixed_t s) {
	struct head *x = head_of(h); if (x) x->scale = wl_fixed_to_double(s);
}
static void h_fin(void *d, struct zwlr_output_head_v1 *h) {
	struct head *x = head_of(h);
	if (!x) return;
	for (int i = 0; i < x->nmodes; i++) zwlr_output_mode_v1_destroy(x->modes[i].m);
	zwlr_output_head_v1_destroy(h);
	int i = x - S.heads;
	memmove(&S.heads[i], &S.heads[i + 1], (S.nheads - i - 1) * sizeof(*x));
	S.nheads--;
	/* the mode listeners point into the moved array: re-point them */
	for (int j = i; j < S.nheads; j++)
		for (int k = 0; k < S.heads[j].nmodes; k++)
			wl_proxy_set_user_data((struct wl_proxy *)S.heads[j].modes[k].m, &S.heads[j].modes[k]);
	if (S.sel_head >= S.nheads) S.sel_head = S.nheads ? S.nheads - 1 : 0;
}
static void h_make(void *d, struct zwlr_output_head_v1 *h, const char *s) {
	struct head *x = head_of(h); if (x) snprintf(x->make, sizeof(x->make), "%s", s);
}
static void h_model(void *d, struct zwlr_output_head_v1 *h, const char *s) {
	struct head *x = head_of(h); if (x) snprintf(x->model, sizeof(x->model), "%s", s);
}
static void h_serial(void *d, struct zwlr_output_head_v1 *h, const char *s) {}
static void h_sync(void *d, struct zwlr_output_head_v1 *h, uint32_t s) {}
static const struct zwlr_output_head_v1_listener head_l = {
	.name = h_name, .description = h_desc, .physical_size = h_phys, .mode = h_mode,
	.enabled = h_enabled, .current_mode = h_cur, .position = h_pos, .transform = h_tr,
	.scale = h_scale, .finished = h_fin, .make = h_make, .model = h_model,
	.serial_number = h_serial, .adaptive_sync = h_sync,
};
static void om_head(void *d, struct zwlr_output_manager_v1 *m, struct zwlr_output_head_v1 *h) {
	if (S.nheads == MAXHEAD) { zwlr_output_head_v1_destroy(h); return; }
	struct head *x = &S.heads[S.nheads++];
	*x = (struct head){ .h = h, .scale = 1, .cur = -1, .enabled = true };
	zwlr_output_head_v1_add_listener(h, &head_l, NULL);
}
static void redraw(void);
static void om_done(void *d, struct zwlr_output_manager_v1 *m, uint32_t serial) {
	S.out_serial = serial;
	S.moving_head = false;
	for (int i = 1; i < S.nheads; i++)
		for (int j = i; j > 0 && strcmp(S.heads[j].name, S.heads[j - 1].name) < 0; j--) {
			struct head tmp = S.heads[j]; S.heads[j] = S.heads[j - 1]; S.heads[j - 1] = tmp;
		}
	for (int j = 0; j < S.nheads; j++)
		for (int k = 0; k < S.heads[j].nmodes; k++)
			wl_proxy_set_user_data((struct wl_proxy *)S.heads[j].modes[k].m, &S.heads[j].modes[k]);
	for (int i = 0; i < S.nheads; i++) head_reset_sel(&S.heads[i]);
	arrange_heads(-1);
	redraw();
}
static void om_fin(void *d, struct zwlr_output_manager_v1 *m) {}
static const struct zwlr_output_manager_v1_listener om_l = { .head = om_head, .done = om_done, .finished = om_fin };

static void cfg_ok(void *d, struct zwlr_output_configuration_v1 *c) {
	snprintf(S.status, sizeof(S.status), "Display settings applied");
	zwlr_output_configuration_v1_destroy(c);
	redraw();
}
static void cfg_fail(void *d, struct zwlr_output_configuration_v1 *c) {
	snprintf(S.status, sizeof(S.status), "Couldn't apply this configuration");
	zwlr_output_configuration_v1_destroy(c);
	for (int i = 0; i < S.nheads; i++) head_reset_sel(&S.heads[i]);
	arrange_heads(-1);
	redraw();
}
static void cfg_cancel(void *d, struct zwlr_output_configuration_v1 *c) {
	snprintf(S.status, sizeof(S.status), "The displays changed, try again");
	zwlr_output_configuration_v1_destroy(c);
	redraw();
}
static const struct zwlr_output_configuration_v1_listener cfg_l = {
	.succeeded = cfg_ok, .failed = cfg_fail, .cancelled = cfg_cancel };

static void display_apply(void) {
	if (!S.outmgr) return;
	arrange_heads(-1);
	struct zwlr_output_configuration_v1 *cfg =
		zwlr_output_manager_v1_create_configuration(S.outmgr, S.out_serial);
	zwlr_output_configuration_v1_add_listener(cfg, &cfg_l, NULL);
	for (int k = 0; k < S.nheads; k++) {
		struct head *h = &S.heads[k];
		if (!h->sel_enabled) { zwlr_output_configuration_v1_disable_head(cfg, h->h); continue; }
		struct zwlr_output_configuration_head_v1 *ch = zwlr_output_configuration_v1_enable_head(cfg, h->h);
		if (h->sel_mode >= 0) zwlr_output_configuration_head_v1_set_mode(ch, h->modes[h->sel_mode].m);
		zwlr_output_configuration_head_v1_set_scale(ch, wl_fixed_from_double(h->sel_scale));
		zwlr_output_configuration_head_v1_set_transform(ch, h->sel_transform);
		zwlr_output_configuration_head_v1_set_position(ch, h->px, h->py);
	}
	zwlr_output_configuration_v1_apply(cfg);
	S.status[0] = 0;
}

/* ---------- Bluetooth / Rede / Som ---------- */

static int list_row(struct canvas *c, int x0, int y, int cw, int id, bool first) {
	if (!first) paint_fill(c, x0 + 1, y, cw - 2, 1, premul(S.theme.menu_field_border, 1));
	if (S.hover == id) look_hover(c, x0 + 4, y + 3, cw - 8, 58, &S.theme);
	hit(x0, y, cw, 64, id);
	return y + 32;
}

static int page_bt(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	if (!bt_ok()) {
		card(c, x0, y, cw, 64);
		text(c, S.font, "No Bluetooth adapter found", x0 + 20, y + 32, x0 + cw, t->bar_fg2);
		return y + 64;
	}
	card(c, x0, y, cw, 64);
	glyph(c, P_BT, x0 + 20, y + 24, t->bar_fg);
	text(c, S.font, "Bluetooth", x0 + 52, y + 24, x0 + cw, t->bar_fg);
	text(c, S.font_small, bt_powered() ? (bt_discovering() ? "Discoverable and searching for devices" : "On") :
		"Off", x0 + 52, y + 42, x0 + cw, t->bar_fg2);
	toggle(c, x0 + cw - 60, y + 22, bt_powered(), S.hover == H_BT_SWITCH);
	hit(x0 + cw - 64, y + 18, 48, 28, H_BT_SWITCH);
	y += 64 + 24;
	if (!bt_powered()) return y;
	text(c, S.font_semi, "Devices", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	int n = bt_ndev() < 8 ? bt_ndev() : 8;
	if (!n) {
		card(c, x0, y, cw, 64);
		text(c, S.font, "Searching for devices...", x0 + 20, y + 32, x0 + cw, t->bar_fg2);
		return y + 64;
	}
	card(c, x0, y, cw, n * 64);
	for (int i = 0; i < n; i++) {
		const struct bt_dev *d = bt_dev(i);
		int cy = list_row(c, x0, y + i * 64, cw, H_BT_DEV + i, i == 0);
		glyph(c, P_BT, x0 + 20, cy - 8, d->connected ? t->accent : t->bar_fg);
		text(c, S.font, d->name, x0 + 52, cy - 8, x0 + cw - 180, t->bar_fg);
		const char *st = d->busy ? (d->connected ? "Disconnecting..." : d->paired ? "Connecting..." : "Pairing...") :
			d->failed ? "Couldn't connect" : d->connected ? "Connected" : d->paired ? "Paired" : "Not paired";
		text(c, S.font_small, st, x0 + 52, cy + 10, x0 + cw - 180, t->bar_fg2);
		const char *act = d->connected ? "Disconnect" : d->paired ? "Connect" : "Pair";
		int aw = paint_text_width(S.font, act);
		text(c, S.font, act, x0 + cw - 20 - aw, cy, x0 + cw, t->link);
	}
	return y + n * 64;
}

static void wifi_glyph(struct canvas *c, float cx, float by, int strength, uint32_t col) {
	int lit = strength > 66 ? 3 : strength > 33 ? 2 : strength > 0 ? 1 : 0;
	uint32_t dim = (col & 0x00ffffff) | 0x50000000;
	paint_rrect(c, cx - 1.5f, by - 3, 3, 3, 1.5f, col);
	for (int w = 0; w < 3; w++) {
		float r = 5.0f + w * 3.6f;
		for (int s = 0; s < 8; s++) {
			float a0 = -2.36f + s * 1.57f / 8, a1 = a0 + 1.57f / 8;
			paint_line(c, cx + r * cosf(a0), by - 1.5f + r * sinf(a0), cx + r * cosf(a1),
				by - 1.5f + r * sinf(a1), 1.3f, w < lit ? col : dim);
		}
	}
}

static void field(struct canvas *c, int x, int y, int w, int f, const char *ph) {
	const struct xde_theme *t = &S.theme;
	bool on = S.field == f;
	look_field(c, x, y, w, 32, t, on);
	const char *v = S.fb[f];
	char dots[3 * 64 + 1] = "";
	if (f == F_HPSK && *v) { /* secret: one dot per character */
		size_t k = 0;
		for (const char *p = v; *p && k < 64; p++) if (((unsigned char)*p & 0xc0) != 0x80) { strcat(dots, "\xe2\x80\xa2"); k++; }
		v = dots;
	}
	int ex = text(c, S.font, *v ? v : ph, x + 10, y + 16, x + w - 8, *v ? t->bar_fg : t->bar_fg2);
	if (on) paint_fill(c, x + 10 + (*v ? ex : 0) + 1, y + 8, 1, 16, premul(t->bar_fg, 1));
	hit(x, y, w, 32, H_FIELD + f);
}
static int kv_row(struct canvas *c, int x, int y, int w, const char *k, const char *v) {
	const struct xde_theme *t = &S.theme;
	text(c, S.font, k, x, y + 14, x + 150, t->bar_fg2);
	text(c, S.font, v && *v ? v : "-", x + 150, y + 14, x + w, t->bar_fg);
	return y + 30;
}
static int active_eth(void) {
	for (int i = 0; i < net_neth(); i++) if (net_eth(i)->active[0]) return i;
	return net_neth() ? 0 : -1;
}
/* IP assignment card of one profile: summary + Edit, or the editor itself */
static int ip_card(struct canvas *c, int x0, int y, int cw, const char *name, const char *path) {
	const struct xde_theme *t = &S.theme;
	bool editing = S.ip_edit && !strcmp(S.ip_path, path);
	int h = editing ? (S.ip_manual ? 64 + 4 * 44 + 48 + 56 : 64 + 44 + 48 + 56) : 64;
	card(c, x0, y, cw, h);
	struct net_ipv4 cur = S.ipcur;
	bool have = S.ipcur_ok;
	char sub[200];
	snprintf(sub, sizeof(sub), "%s: %s%s", name, !have ? "unknown" : cur.manual ? "Manual" : "Automatic (DHCP)",
		have && cur.ip6_off ? ", IPv6 off" : "");
	text(c, S.font, "IP assignment", x0 + 20, y + 24, x0 + 400, t->bar_fg);
	text(c, S.font_small, sub, x0 + 20, y + 44, x0 + cw - 140, t->bar_fg2);
	if (!editing) {
		button(c, x0 + cw - 20 - 96, y + 16, 96, "Edit", false, H_IP_EDIT);
		return y + h;
	}
	static const char *m[] = { "Automatic (DHCP)", "Manual" };
	choice_row(c, x0, y, cw, "", NULL, m, 2, S.ip_manual, H_IP_AUTO);
	int fy = y + 64, lx = x0 + 20, fx = x0 + 200, fw = cw - 220;
	if (S.ip_manual) {
		text(c, S.font, "IP address", lx, fy + 16, fx, t->bar_fg); field(c, fx, fy, fw, F_ADDR, "192.168.0.50"); fy += 44;
		text(c, S.font, "Prefix length", lx, fy + 16, fx, t->bar_fg); field(c, fx, fy, 120, F_PREFIX, "24"); fy += 44;
		text(c, S.font, "Gateway", lx, fy + 16, fx, t->bar_fg); field(c, fx, fy, fw, F_GW, "192.168.0.1"); fy += 44;
	}
	text(c, S.font, "DNS servers", lx, fy + 16, fx, t->bar_fg);
	field(c, fx, fy, fw, F_DNS, S.ip_manual ? "1.1.1.1, 8.8.8.8" : "Automatic"); fy += 44;
	text(c, S.font, "IPv6", lx, fy + 20, fx, t->bar_fg);
	text(c, S.font_small, S.ip6_off ? "Off" : "Automatic", fx + 52, fy + 20, fx + fw, t->bar_fg2);
	toggle(c, fx, fy + 10, !S.ip6_off, S.hover == H_IP6);
	hit(fx - 4, fy + 6, 48, 28, H_IP6);
	fy += 48;
	button(c, x0 + cw - 20 - 96, fy + 8, 96, "Save", true, H_IP_SAVE);
	button(c, x0 + cw - 20 - 96 - 8 - 96, fy + 8, 96, "Cancel", false, H_IP_CANCEL);
	if (S.msg[0]) text(c, S.font_small, S.msg, lx, fy + 24, x0 + cw - 220, t->bar_fg2);
	return y + h;
}
/* Ethernet like KDE: live properties, IPv4 editor, every wired profile */
static int page_wired(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	struct net_wired_info *w = &S.winfo;
	if (!w->iface[0] && !net_neth()) return y;
	text(c, S.font_semi, "Ethernet", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	/* properties, two columns */
	card(c, x0, y, cw, 4 * 30 + 24);
	char spd[32] = "";
	if (w->speed) snprintf(spd, sizeof(spd), "%u Mb/s", w->speed);
	int col = (cw - 40) / 2, ry = y + 12;
	ry = kv_row(c, x0 + 20, ry, col, "IPv4 address", w->ip4);
	ry = kv_row(c, x0 + 20, ry, col, "Gateway", w->gw4);
	ry = kv_row(c, x0 + 20, ry, col, "DNS servers", w->dns);
	kv_row(c, x0 + 20, ry, col, "IPv6 address", w->ip6);
	ry = y + 12;
	ry = kv_row(c, x0 + 20 + col, ry, col, "Interface", w->iface);
	ry = kv_row(c, x0 + 20 + col, ry, col, "MAC address", w->mac);
	ry = kv_row(c, x0 + 20 + col, ry, col, "Link speed", spd);
	kv_row(c, x0 + 20 + col, ry, col, "State", w->up ? "Connected" : "Disconnected");
	y += 4 * 30 + 24 + 12;
	/* IP assignment of the cable profile */
	int ei = active_eth();
	if (ei >= 0 && !(S.ip_edit && S.ip_known)) {
		y = ip_card(c, x0, y, cw, net_eth(ei)->id, net_eth(ei)->path) + 24;
	}
	/* profiles */
	if (net_neth()) {
		text(c, S.font_semi, "Wired profiles", x0 + 4, y, x0 + cw, t->bar_fg);
		y += 16;
		int n = net_neth() < 8 ? net_neth() : 8;
		card(c, x0, y, cw, n * 64);
		for (int i = 0; i < n; i++) {
			const struct net_eth *e = net_eth(i);
			int cy = list_row(c, x0, y + i * 64, cw, H_ETH + i, i == 0);
			text(c, S.font, e->id, x0 + 20, cy - 8, x0 + cw - 160, t->bar_fg);
			text(c, S.font_small, e->active[0] ? "Connected" : "Not connected", x0 + 20, cy + 10, x0 + cw - 160, t->bar_fg2);
			const char *act = e->active[0] ? "Disconnect" : "Connect";
			int aw = paint_text_width(S.font, act);
			text(c, S.font, act, x0 + cw - 20 - aw, cy, x0 + cw, t->link);
		}
		y += n * 64 + 24;
	}
	return y;
}

static int wifi_more(struct canvas *c, int x0, int y, int cw);
static int known_nets(struct canvas *c, int x0, int y, int cw);
static int page_net(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	if (!net_ok()) {
		card(c, x0, y, cw, 64);
		text(c, S.font, "NetworkManager is not running", x0 + 20, y + 32, x0 + cw, t->bar_fg2);
		return y + 64;
	}
	card(c, x0, y, cw, 64);
	if (net_has_wifi()) glyph(c, P_NET, x0 + 20, y + 22, t->bar_fg);
	else { /* RJ45 plug, same drawing idea as the flyout */
		float gx = x0 + 20, gy = y + 22;
		paint_rrect(c, gx + 2, gy + 2, 12, 10, 1.5f, t->bar_fg);
		paint_rrect(c, gx + 3.3f, gy + 3.3f, 9.4f, 7.4f, 1, t->menu_field);
		for (int k = 0; k < 3; k++) paint_fill(c, (int)gx + 5 + k * 2, (int)gy + 5, 1, 3, premul(t->bar_fg, 1));
		paint_fill(c, (int)gx + 7, (int)gy + 12, 2, 4, premul(t->bar_fg, 1));
	}
	text(c, S.font, net_has_wifi() ? "Wi-Fi" : "Ethernet", x0 + 52, y + 24, x0 + cw, t->bar_fg);
	const char *st = net_kind() == NET_WIFI ? "Connected" : net_kind() == NET_WIRED ? "Connected by cable" :
		net_has_wifi() && !net_wifi_enabled() ? "Off" : "Not connected";
	text(c, S.font_small, st, x0 + 52, y + 42, x0 + cw, t->bar_fg2);
	if (net_has_wifi()) {
		toggle(c, x0 + cw - 60, y + 22, net_wifi_enabled(), S.hover == H_WIFI_SWITCH);
		hit(x0 + cw - 64, y + 18, 48, 28, H_WIFI_SWITCH);
	}
	y += 64 + 24;
	int n = net_wifi_enabled() ? (net_naps() < 8 ? net_naps() : 8) : 0;
	if (n) {
		text(c, S.font_semi, "Available networks", x0 + 4, y, x0 + cw, t->bar_fg);
		y += 16;
		int extra = S.pw_ap >= 0 ? 56 : 0;
		card(c, x0, y, cw, n * 64 + extra);
		int ry = y;
		for (int i = 0; i < n; i++) {
			const struct net_ap *a = net_ap(i);
			int cy = list_row(c, x0, ry, cw, H_AP + i, i == 0);
			wifi_glyph(c, x0 + 28, cy + 8, a->strength, t->bar_fg);
			text(c, S.font, a->ssid, x0 + 52, cy - 8, x0 + cw - 160, t->bar_fg);
			char sub[64];
			snprintf(sub, sizeof(sub), "%s%s", a->active ? "Connected, " : "", a->secure ? "Secured" : "Open");
			text(c, S.font_small, sub, x0 + 52, cy + 10, x0 + cw - 160, t->bar_fg2);
			const char *act = a->active ? "Disconnect" : "Connect";
			int aw = paint_text_width(S.font, act);
			text(c, S.font, act, x0 + cw - 20 - aw, cy, x0 + cw, t->link);
			ry += 64;
			if (i == S.pw_ap) {
				int fw = cw - 40 - 128;
				look_field(c, x0 + 20, ry + 4, fw, 32, t, true);
				char dots[3 * 64 + 1] = "";
				size_t k = 0;
				for (const char *p = S.pw; *p && k < 64; p++)
					if (((unsigned char)*p & 0xc0) != 0x80) { strcat(dots, "\xe2\x80\xa2"); k++; }
				int ex = text(c, S.font, k ? dots : "Network security key", x0 + 30, ry + 20,
					x0 + 20 + fw - 8, k ? t->bar_fg : t->bar_fg2);
				paint_fill(c, x0 + 30 + (k ? ex : 0) + 1, ry + 12, 1, 16, premul(t->bar_fg, 1));
				hit(x0 + 20, ry + 4, fw, 32, H_PW);
				button(c, x0 + cw - 20 - 116, ry + 4, 116, "Connect", true, H_PW_GO);
				ry += 56;
			}
		}
		y = ry + 24;
	}
	y = wifi_more(c, x0, y, cw);
	y = page_wired(c, x0, y, cw);
	if (net_nvpn()) {
		text(c, S.font_semi, "VPN", x0 + 4, y, x0 + cw, t->bar_fg);
		y += 16;
		card(c, x0, y, cw, net_nvpn() * 64);
		for (int i = 0; i < net_nvpn(); i++) {
			const struct net_vpn *v = net_vpn(i);
			int cy = list_row(c, x0, y + i * 64, cw, H_VPN + i, i == 0);
			text(c, S.font, v->id, x0 + 20, cy, x0 + cw - 80, t->bar_fg);
			toggle(c, x0 + cw - 60, cy - 10, v->active[0] != 0, false);
		}
		y += net_nvpn() * 64 + 24;
	}
	return known_nets(c, x0, y, cw);
}

static int slider_x0, slider_x1;
static int drag_id = H_SLIDER; /* which slider the drag moves */
/* slider track + thumb from slider_x0 to slider_x1 at height sy */
static void vslider(struct canvas *c, int sy, float vol, bool muted, int id) {
	look_slider(c, slider_x0, slider_x1, sy, &S.theme, vol, muted, S.hover == id || (S.dragging && drag_id == id));
	hit(slider_x0 - 10, sy - 14, slider_x1 - slider_x0 + 20, 28, id);
}
/* Input + Volume mixer cards under Output */
static int sound_more(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	char pct[16];
	int ns = audio_n(AK_SOURCE);
	if (ns) {
		y += 32;
		text(c, S.font_semi, "Input", x0 + 4, y, x0 + cw, t->bar_fg);
		y += 16;
		card(c, x0, y, cw, 64 + ns * 64);
		int d = audio_default_of(AK_SOURCE), sy = y + 32;
		bool mm = audio_mute_of(AK_SOURCE, d);
		float v = audio_vol_of(AK_SOURCE, d);
		text(c, S.font, "Microphone", x0 + 20, sy, x0 + 112, t->bar_fg);
		vslider(c, sy, v, mm, H_MIC_SLIDER);
		snprintf(pct, sizeof(pct), "%d", (int)(v * 100 + 0.5f));
		text(c, S.font_semi, pct, x0 + cw - 60, sy, x0 + cw, t->bar_fg);
		if (S.hover == H_MIC_MUTE) look_hover(c, x0 + 116, sy - 16, 32, 32, t);
		uint32_t fg = mm ? t->bar_fg2 : t->bar_fg;
		paint_rrect(c, x0 + 127, sy - 9, 8, 12, 4, fg);
		paint_line(c, x0 + 124, sy - 1, x0 + 131, sy + 5, 1.2f, fg);
		paint_line(c, x0 + 138, sy - 1, x0 + 131, sy + 5, 1.2f, fg);
		paint_line(c, x0 + 131, sy + 5, x0 + 131, sy + 9, 1.2f, fg);
		if (mm) paint_line(c, x0 + 122, sy - 9, x0 + 142, sy + 9, 1.4f, t->bar_fg);
		hit(x0 + 116, sy - 16, 32, 32, H_MIC_MUTE);
		for (int i = 0; i < ns; i++) {
			int cy = list_row(c, x0, y + 64 + i * 64, cw, H_SRC + i, false);
			radio(c, x0 + 30, cy, i == d);
			text(c, S.font, audio_node(AK_SOURCE, i)->desc, x0 + 56, cy, x0 + cw - 20, t->bar_fg);
		}
		y += 64 + ns * 64;
	}
	int na = audio_n(AK_STREAM);
	y += 32;
	text(c, S.font_semi, "Volume mixer", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	if (!na) {
		card(c, x0, y, cw, 64);
		text(c, S.font, "No app is playing sound", x0 + 20, y + 32, x0 + cw, t->bar_fg2);
		return y + 64;
	}
	card(c, x0, y, cw, na * 64);
	for (int i = 0; i < na; i++) {
		const struct audio_sink *nd = audio_node(AK_STREAM, i);
		int ry = y + i * 64, sy = ry + 32;
		if (i) paint_fill(c, x0 + 1, ry, cw - 2, 1, premul(t->menu_field_border, 1));
		bool am = audio_mute_of(AK_STREAM, i);
		float v = audio_vol_of(AK_STREAM, i);
		if (S.hover == H_APP_MUTE + i) look_hover(c, x0 + 12, sy - 18, 36, 36, t);
		/* letter tile: Settings links no icon theme code */
		paint_rrect(c, x0 + 18, sy - 12, 24, 24, 5, t->accent);
		char l[2] = { (char)toupper((unsigned char)nd->name[0]), 0 };
		text(c, S.font_semi, l, x0 + 30 - paint_text_width(S.font_semi, l) / 2, sy, x0 + 42, look_on_accent(&S.theme));
		if (am) paint_line(c, x0 + 14, sy - 14, x0 + 46, sy + 14, 2, t->bar_fg);
		hit(x0 + 12, sy - 18, 36, 36, H_APP_MUTE + i);
		text(c, S.font, nd->name, x0 + 56, sy - 6, x0 + 156, t->bar_fg);
		if (nd->desc && *nd->desc) text(c, S.font_small, nd->desc, x0 + 56, sy + 12, x0 + 156, t->bar_fg2);
		vslider(c, sy, v, am, H_APP_SL + i);
		snprintf(pct, sizeof(pct), "%d", (int)(v * 100 + 0.5f));
		text(c, S.font_semi, pct, x0 + cw - 60, sy, x0 + cw, t->bar_fg);
	}
	return y + na * 64;
}
static int page_sound(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	if (!audio_ok()) {
		card(c, x0, y, cw, 64);
		text(c, S.font, "No sound output (PipeWire stopped)", x0 + 20, y + 32, x0 + cw, t->bar_fg2);
		return y + 64;
	}
	text(c, S.font_semi, "Output", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	int n = audio_nsinks();
	card(c, x0, y, cw, 64 + n * 64);
	text(c, S.font, "Volume", x0 + 20, y + 32, x0 + cw, t->bar_fg);
	float vol = audio_volume();
	slider_x0 = x0 + 160;
	slider_x1 = x0 + cw - 80;
	int sy = y + 32;
	vslider(c, sy, vol, audio_muted(), H_SLIDER);
	char pct[16];
	snprintf(pct, sizeof(pct), "%d", (int)(vol * 100 + 0.5f));
	text(c, S.font_semi, pct, x0 + cw - 60, sy, x0 + cw, t->bar_fg);
	/* mute on the speaker glyph */
	if (S.hover == H_MUTE) look_hover(c, x0 + 116, sy - 16, 32, 32, t);
	glyph(c, P_SOUND, x0 + 124, sy - 8, audio_muted() ? t->bar_fg2 : t->bar_fg);
	if (audio_muted()) paint_line(c, x0 + 122, sy - 9, x0 + 142, sy + 9, 1.4f, t->bar_fg);
	hit(x0 + 116, sy - 16, 32, 32, H_MUTE);
	for (int i = 0; i < n; i++) {
		int cy = list_row(c, x0, y + 64 + i * 64, cw, H_SINK + i, false);
		radio(c, x0 + 30, cy, i == audio_default());
		text(c, S.font, audio_sink(i)->desc, x0 + 56, cy, x0 + cw - 20, t->bar_fg);
	}
	return sound_more(c, x0, y + 64 + n * 64, cw);
}

/* ---------- what pages.c draws with ---------- */

const struct ui *ui(void) {
	static struct ui u;
	u = (struct ui){ &S.theme, S.font, S.font_semi, S.font_small, S.font_title, S.font_mono, S.conf, S.hover, S.h };
	return &u;
}
int ui_text(struct canvas *c, struct fcft_font *f, const char *s, int x, int cy, int maxx, uint32_t col) { return text(c, f, s, x, cy, maxx, col); }
bool ui_display(int i, char *name, size_t nl, char *what, size_t wl) {
	int n = 0;
	for (int k = 0; k < S.nheads; k++) {
		const struct head *h = &S.heads[k];
		if (!h->enabled || n++ != i) continue;
		snprintf(name, nl, "Display %s", h->name);
		int l = 0;
		if (h->cur >= 0 && h->cur < h->nmodes) {
			const struct mode *m = &h->modes[h->cur];
			l = snprintf(what, wl, "%d x %d", m->w, m->h);
			if (m->refresh) l += snprintf(what + l, wl - l, ", %.0f Hz", m->refresh / 1000.0);
		}
		else l = snprintf(what, wl, "on");
		if (h->scale != 1) l += snprintf(what + l, wl - l, ", %.0f %%", h->scale * 100);
		if (h->make[0] || h->model[0]) snprintf(what + l, wl - l, "  (%s%s%s)", h->make, h->make[0] ? " " : "", h->model);
		return true;
	}
	return false;
}
void ui_hit(int x, int y, int w, int h, int id) { hit(x, y, w, h, id); }
void ui_card(struct canvas *c, int x, int y, int w, int h) { card(c, x, y, w, h); }
void ui_button(struct canvas *c, int x, int y, int w, const char *label, bool primary, int id) { button(c, x, y, w, label, primary, id); }
void ui_radio(struct canvas *c, float cx, float cy, bool on) { radio(c, cx, cy, on); }
void ui_toggle(struct canvas *c, int x, int y, bool on, int id) {
	toggle(c, x, y, on, S.hover == id);
	hit(x - 4, y - 4, 48, 28, id);
}
void ui_sep(struct canvas *c, int x0, int y, int cw) { paint_fill(c, x0 + 1, y, cw - 2, 1, premul(S.theme.menu_field_border, 1)); }

/* ---------- frame ---------- */

static void frame_done(void *d, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener frame_l = { .done = frame_done };

/* pages whose name or words contain what was typed in the search field */
static int nav_filter(int *out) {
	int n = 0;
	for (int k = 0; k < NNAV; k++) {
		int p = nav[k].page;
		if (p >= 0 && (strcasestr(page_names[p], S.fb[F_SEARCH]) || strcasestr(page_words[p], S.fb[F_SEARCH]))) out[n++] = p;
	}
	return n;
}

static void draw(void) {
	if (!S.configured) return;
	if (S.frame_pending) { S.dirty = true; return; }
	struct canvas c = hidpi_canvas(S.surf, S.w, S.h);
	struct buf *x = get_buf(c.pw, c.ph);
	if (!x) { S.dirty = true; return; }
	c.px = x->px;
	const struct xde_theme *t = &S.theme;
	S.nhits = 0;
	paint_fill(&c, 0, 0, S.w, S.h, premul(t->menu_bg | 0xff000000, 1));
	/* places: the pages in groups, or what the search found */
	paint_fill(&c, NAV_W, 0, S.w - NAV_W, S.h, premul(t->menu_field, 1));
	int found[NPAGES], nf = nav_filter(found);
	int step = (S.h - HEAD_H - 16) / NNAV, gh = 26; /* low windows: closer rows */
	if (step > 30) step = 30;
	if (step < 26) gh = step;
	for (int k = 0, y = HEAD_H + 6; k < (S.fb[F_SEARCH][0] ? nf : NNAV); k++) {
		int pg = S.fb[F_SEARCH][0] ? found[k] : nav[k].page;
		if (pg < 0) {
			text(&c, S.font_small, nav[k].group, 14, y + gh / 2 + 2, NAV_W - 8, t->bar_fg2);
			y += gh;
			continue;
		}
		if (pg == S.page) look_sel(&c, 6, y, NAV_W - 13, step - 1, t);
		else if (S.hover == H_NAV + pg) look_hover(&c, 6, y, NAV_W - 13, step - 1, t);
		glyph(&c, pg, 18, y + (step - 1) / 2 - 8, t->bar_fg);
		text(&c, S.font, page_names[pg], 44, y + (step - 1) / 2 + 1, NAV_W - 12, t->bar_fg);
		hit(6, y, NAV_W - 13, step, H_NAV + pg);
		y += step;
	}
	if (S.fb[F_SEARCH][0] && !nf) text(&c, S.font_small, "Nothing found", 14, HEAD_H + 22, NAV_W - 8, t->bar_fg2);
	paint_fill(&c, NAV_W - 1, HEAD_H, 1, S.h - HEAD_H, premul(t->menu_field_border, 1));
	/* content */
	int x0 = NAV_W + 16, cw = S.w - x0 - 24;
	if (cw > 980) cw = 980;
	int y = HEAD_H + 16 - S.scroll;
	switch (S.page) {
	case P_PERSO: y = page_perso(&c, x0, y, cw); break;
	case P_DISPLAY: y = page_display(&c, x0, y, cw); break;
	case P_BT: y = page_bt(&c, x0, y, cw); break;
	case P_NET: y = page_net(&c, x0, y, cw); break;
	case P_SOUND: y = page_sound(&c, x0, y, cw); break;
	case P_TASKBAR: y = page_taskbar(&c, x0, y, cw); break;
	case P_KEYBOARD: y = page_keyboard(&c, x0, y, cw); break;
	case P_MOUSE: y = page_mouse(&c, x0, y, cw); break;
	case P_CLIP: y = page_clip(&c, x0, y, cw); break;
	case P_DEFAULTS: y = page_defaults(&c, x0, y, cw); break;
	case P_STARTUP: y = page_startup(&c, x0, y, cw); break;
	case P_POWER: y = page_power(&c, x0, y, cw); break;
	case P_ACCOUNT: y = page_account(&c, x0, y, cw); break;
	case P_ABOUT: y = page_about(&c, x0, y, cw); break;
	}
	S.content_h = y + S.scroll;
	/* the strip with the search field and the title stays put over scrolled content */
	paint_fill(&c, 0, 0, S.w, HEAD_H, premul(t->title_active, 1));
	paint_fill(&c, 0, HEAD_H - 1, S.w, 1, premul(t->menu_field_border, 1));
	hit(NAV_W, 0, S.w - NAV_W, HEAD_H, -1);
	field(&c, 8, 8, NAV_W - 16, F_SEARCH, "Search");
	text(&c, S.font_title, page_names[S.page], x0, HEAD_H / 2, x0 + cw, t->bar_fg);
	/* tests: where every clickable thing is (surface coords) */
	static const char *hits_out = (const char *)1;
	if (hits_out == (const char *)1) hits_out = getenv("XDE_SETTINGS_HITS");
	if (hits_out) {
		FILE *hf = fopen(hits_out, "w");
		if (hf) {
			for (int i = 0; i < S.nhits; i++)
				fprintf(hf, "%d %d %d %d %d\n", S.hits[i].id, S.hits[i].x, S.hits[i].y, S.hits[i].w, S.hits[i].h);
			fclose(hf);
		}
	}
	hidpi_attach(S.surf, x->wl, S.w, S.h);
	struct wl_callback *cb = wl_surface_frame(S.surf);
	wl_callback_add_listener(cb, &frame_l, NULL);
	S.frame_pending = true;
	wl_surface_commit(S.surf);
	x->busy = true;
	S.dirty = false;
}
static void frame_done(void *d, struct wl_callback *cb, uint32_t t) {
	wl_callback_destroy(cb);
	S.frame_pending = false;
	if (S.dirty) draw();
}
static void redraw(void) { S.dirty = true; if (!S.frame_pending) draw(); }
static void rescale(void *d) { redraw(); }

/* module callbacks */
void audio_changed(void) { redraw(); }
void net_changed(void) {
	if (S.pw_ap >= net_naps()) S.pw_ap = -1;
	if (S.page == P_NET) { /* only while the page shows it */
		net_wired_details(&S.winfo);
		net_wifi_details(&S.wfinfo);
		if (S.ip_edit) S.ipcur_ok = net_conn_get_ipv4(S.ip_path, &S.ipcur);
		else S.ipcur_ok = net_eth_get_ipv4(active_eth(), &S.ipcur);
	}
	redraw();
}
void bt_changed(void) { redraw(); }
void bt_request_ui(void) {}

/* ---------- actions ---------- */

static void hotspot_defaults(void);
static void set_page(int p) {
	if (p == S.page) return;
	if (S.page == P_BT) bt_scan(false);
	S.page = p;
	pages_leave();
	about_leave();
	S.scroll = 0;
	S.field = -1;
	S.ip_edit = S.sc_adding = false;
	S.msg[0] = 0;
	if (p == P_NET) { hotspot_defaults(); net_changed(); }
	S.pw_ap = -1;
	explicit_bzero(S.pw, sizeof(S.pw));
	if (p == P_BT) bt_scan(true);
	redraw();
}

/* Up and Down follow the sidebar */
static void nav_step(int d) {
	int k = 0;
	while (nav[k].page != S.page) k++;
	do k = (k + d + NNAV) % NNAV; while (nav[k].page < 0);
	set_page(nav[k].page);
}
static void slide(double x) {
	float v = (float)((x - slider_x0) / (double)(slider_x1 - slider_x0));
	v = roundf((v < 0 ? 0 : v > 1 ? 1 : v) * 100) / 100;
	if (drag_id == H_MIC_SLIDER) audio_set_vol_of(AK_SOURCE, audio_default_of(AK_SOURCE), v);
	else if (drag_id >= H_APP_SL && drag_id < H_APP_SL + 50) audio_set_vol_of(AK_STREAM, drag_id - H_APP_SL, v);
	else audio_set_volume(v);
}

static void wifi_connect_typed(void) {
	if (S.pw_ap < 0 || !S.pw[0]) return;
	net_connect(S.pw_ap, S.pw);
	S.pw_ap = -1;
	explicit_bzero(S.pw, sizeof(S.pw));
	redraw();
}

/* ---------- Identify ---------- */

#define ID_W 200
#define ID_H 200
static void o_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp,
	const char *mk, const char *md, int32_t tr) {}
static void o_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {}
static void o_done(void *d, struct wl_output *o) {}
static void o_scale(void *d, struct wl_output *o, int32_t s) {}
static void o_name(void *d, struct wl_output *o, const char *n) {
	int i = (int)(intptr_t)d;
	snprintf(S.idf[i].name, sizeof(S.idf[i].name), "%s", n);
}
static void o_desc(void *d, struct wl_output *o, const char *n) {}
static const struct wl_output_listener out_l = {
	.geometry = o_geom, .mode = o_mode, .done = o_done, .scale = o_scale, .name = o_name, .description = o_desc };

static void identify_hide(void) {
	for (int i = 0; i < S.nidf; i++) {
		if (!S.idf[i].surf) continue;
		zwlr_layer_surface_v1_destroy(S.idf[i].lsurf);
		wl_surface_destroy(S.idf[i].surf);
		if (S.idf[i].buf.wl) { wl_buffer_destroy(S.idf[i].buf.wl); munmap(S.idf[i].buf.px, S.idf[i].buf.size); }
		S.idf[i].surf = NULL;
		S.idf[i].lsurf = NULL;
		memset(&S.idf[i].buf, 0, sizeof(S.idf[i].buf));
	}
}

static void id_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
	int i = (int)(intptr_t)d;
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	if (S.idf[i].buf.wl) return;
	int num = 0;
	for (int k = 0; k < S.nheads; k++) if (!strcmp(S.heads[k].name, S.idf[i].name)) num = k + 1;
	size_t size = (size_t)ID_W * ID_H * 4;
	int fd = memfd_create("xde-identify", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); return; }
	uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	struct wl_shm_pool *pool = wl_shm_create_pool(S.shm, fd, size);
	S.idf[i].buf.wl = wl_shm_pool_create_buffer(pool, 0, ID_W, ID_H, ID_W * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	S.idf[i].buf.px = px;
	S.idf[i].buf.size = size;
	struct canvas c = { px, ID_W, ID_H };
	memset(px, 0, size);
	look_panel(&c, 0, 0, ID_W, ID_H, &S.theme);
	char n[16];
	snprintf(n, sizeof(n), "%d", num);
	int nw = paint_text_width(S.font_huge, n);
	paint_text(&c, S.font_huge, n, (ID_W - nw) / 2, ID_H / 2 + (S.font_huge ? S.font_huge->ascent / 2 - 6 : 30), ID_W, S.theme.bar_fg);
	int cw = paint_text_width(S.font_small, S.idf[i].name);
	paint_text(&c, S.font_small, S.idf[i].name, (ID_W - cw) / 2, ID_H - 16, ID_W, S.theme.bar_fg2);
	wl_surface_attach(S.idf[i].surf, S.idf[i].buf.wl, 0, 0);
	wl_surface_damage_buffer(S.idf[i].surf, 0, 0, ID_W, ID_H);
	wl_surface_commit(S.idf[i].surf);
}
static void id_closed(void *d, struct zwlr_layer_surface_v1 *ls) {}
static const struct zwlr_layer_surface_v1_listener id_l = { .configure = id_configure, .closed = id_closed };

static void identify_show(void) {
	if (!S.ls || !S.nidf) return;
	identify_hide();
	if (!S.font_huge) S.font_huge = paint_font("pixelsize=120:weight=semibold");
	for (int i = 0; i < S.nidf; i++) {
		S.idf[i].surf = wl_compositor_create_surface(S.comp);
		S.idf[i].lsurf = zwlr_layer_shell_v1_get_layer_surface(S.ls, S.idf[i].surf, S.idf[i].o,
			ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "xde-identify");
		zwlr_layer_surface_v1_add_listener(S.idf[i].lsurf, &id_l, (void *)(intptr_t)i);
		zwlr_layer_surface_v1_set_size(S.idf[i].lsurf, ID_W, ID_H);
		zwlr_layer_surface_v1_set_anchor(S.idf[i].lsurf, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
		zwlr_layer_surface_v1_set_margin(S.idf[i].lsurf, 0, 0, 48, 48);
		/* clicks go through: the user can keep working while it shows */
		struct wl_region *empty = wl_compositor_create_region(S.comp);
		wl_surface_set_input_region(S.idf[i].surf, empty);
		wl_region_destroy(empty);
		wl_surface_commit(S.idf[i].surf);
	}
	struct itimerspec its = { .it_value = { 3, 0 } };
	timerfd_settime(S.idfd, 0, &its, NULL);
}

/* Resolution stepper walks distinct sizes (keeping the closest refresh),
 * the refresh stepper walks the rates of the chosen size. */
static void step_size(struct head *h, int dir) {
	if (h->sel_mode < 0 || !h->nmodes) return;
	struct mode *cur = &h->modes[h->sel_mode];
	int sizes[MAXMODE], n = 0, at = 0;
	for (int i = 0; i < h->nmodes; i++) {
		bool seen = false;
		for (int k = 0; k < n; k++)
			seen |= h->modes[sizes[k]].w == h->modes[i].w && h->modes[sizes[k]].h == h->modes[i].h;
		if (seen) continue;
		if (h->modes[i].w == cur->w && h->modes[i].h == cur->h) at = n;
		sizes[n++] = i;
	}
	struct mode *to = &h->modes[sizes[(at + dir + n) % n]];
	int best = -1;
	for (int i = 0; i < h->nmodes; i++) {
		struct mode *m = &h->modes[i];
		if (m->w != to->w || m->h != to->h) continue;
		if (best < 0 || abs(m->refresh - cur->refresh) < abs(h->modes[best].refresh - cur->refresh)) best = i;
	}
	if (best >= 0) h->sel_mode = best;
}
static int by_refresh(const void *a, const void *b) {
	return ((const struct mode *)*(void *const *)a)->refresh - ((const struct mode *)*(void *const *)b)->refresh;
}
static void step_hz(struct head *h, int dir) {
	if (h->sel_mode < 0) return;
	struct mode *cur = &h->modes[h->sel_mode];
	struct mode *same[MAXMODE];
	int n = 0, at = 0;
	for (int i = 0; i < h->nmodes; i++)
		if (h->modes[i].w == cur->w && h->modes[i].h == cur->h) same[n++] = &h->modes[i];
	qsort(same, n, sizeof(same[0]), by_refresh);
	for (int k = 0; k < n; k++) if (same[k] == cur) at = k;
	h->sel_mode = (int)(same[(at + dir + n) % n] - h->modes);
}

/* ---------- Taskbar ---------- */

static char bar_conf[600];
static void bar_get(const char *key, char *out, int n, const char *def) {
	themefile_conf_get(bar_conf, key, out, n, def);
}
/* layout = "<align> <modules...>": only the first word changes here */
static void set_align(const char *word) {
	char v[256], out[300];
	bar_get("layout", v, sizeof(v), "left start windows icons bluetooth network sound clock bell");
	char *rest = v;
	if (!strncmp(v, "center", 6) || !strncmp(v, "left", 4) || !strncmp(v, "startleft", 9)) {
		rest = strchr(v, ' ');
		rest = rest ? rest + 1 : (char *)"";
	}
	snprintf(out, sizeof(out), "%s %s", word, rest);
	themefile_conf_set(bar_conf, "layout", out);
}
static const char *tb_pos[] = { "bottom", "top", "left", "right" };
static const char *tb_pos_l[] = { "Bottom", "Top", "Left", "Right" };
static const char *tb_align[] = { "center", "left", "startleft" };
static const char *tb_align_l[] = { "Center", "Left", "Menu left, apps centered" };
static void taskbar_click(int id) {
	if (id >= H_TB_POS && id < H_TB_POS + 4) themefile_conf_set(bar_conf, "position", tb_pos[id - H_TB_POS]);
	else if (id >= H_TB_ALIGN && id < H_TB_ALIGN + 3) set_align(tb_align[id - H_TB_ALIGN]);
	else if (id >= H_TB_SCREENS && id < H_TB_SCREENS + 2) themefile_conf_set(bar_conf, "screens", id == H_TB_SCREENS ? "all" : "main");
}
/* one card row: label on the left, choice pills on the right */
static int choice_row(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub,
		const char **opts, int n, int cur, int id0) {
	const struct xde_theme *t = &S.theme;
	int rh = 64;
	text(c, S.font, label, x0 + 20, y + (sub ? 26 : rh / 2), x0 + 260, t->bar_fg);
	if (sub) text(c, S.font_small, sub, x0 + 20, y + 44, x0 + 260, t->bar_fg2);
	int x = x0 + cw - 20;
	for (int k = n - 1; k >= 0; k--) {
		int w = paint_text_width(S.font, opts[k]) + 28;
		x -= w;
		bool on = k == cur;
		look_button(c, x, y + 16, w, 32, t, S.hover == id0 + k && !on, on);
		text(c, S.font, opts[k], x + 14, y + 32, x + w, t->bar_fg);
		hit(x, y + 16, w, 32, id0 + k);
		x -= 8;
	}
	return y + rh;
}
static int stepper(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub, const char *val, int idp);
static int toggle_row(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub, bool on, int id);
static void sep(struct canvas *c, int x0, int y, int cw);
static int bar_int(const char *k, int def) {
	char v[32];
	bar_get(k, v, sizeof(v), "");
	return v[0] ? atoi(v) : def;
}
static void bar_int_set(const char *k, int v) {
	char s[32];
	snprintf(s, sizeof(s), "%d", v);
	themefile_conf_set(bar_conf, k, s);
}
/* taskpins = "a.desktop;b.desktop;" (same list xde-bar keeps) */
static int pins_read(char ids[][160], int max) {
	char v[2048];
	bar_get("taskpins", v, sizeof(v), "");
	int n = 0;
	for (char *t = strtok(v, ";"); t && n < max; t = strtok(NULL, ";")) snprintf(ids[n++], 160, "%s", t);
	return n;
}
static void pins_write(char ids[][160], int n) {
	char v[2048] = "";
	size_t u = 0;
	for (int i = 0; i < n && u < sizeof(v); i++) u += snprintf(v + u, sizeof(v) - u, "%s;", ids[i]);
	themefile_conf_set(bar_conf, "taskpins", v);
}
/* Name= of a desktop id, else the id without .desktop */
static void pin_name(const char *id, char *out, size_t n) {
	const char *home = getenv("HOME");
	char p[700], line[512];
	const char *dirs[] = { "%s/.local/share/applications/%s", "/usr/share/applications/%s%s",
		"/var/lib/flatpak/exports/share/applications/%s%s", "/usr/local/share/applications/%s%s" };
	snprintf(out, n, "%s", id);
	char *dot = strstr(out, ".desktop");
	if (dot) *dot = 0;
	for (int d = 0; d < 4; d++) {
		if (d == 0) snprintf(p, sizeof(p), dirs[0], home ? home : "", id);
		else snprintf(p, sizeof(p), dirs[d], "", id);
		FILE *f = fopen(p, "r");
		if (!f) continue;
		while (fgets(line, sizeof(line), f))
			if (!strncmp(line, "Name=", 5)) {
				line[strcspn(line, "\r\n")] = 0;
				snprintf(out, n, "%s", line + 5);
				break;
			}
		fclose(f);
		return;
	}
}
static void pins_click(int id) {
	char ids[24][160];
	int n = pins_read(ids, 24), i;
	char tmp[160];
	if (id >= H_PIN_DEL && (i = id - H_PIN_DEL) < n) {
		memmove(ids[i], ids[i + 1], (n - i - 1) * 160);
		n--;
	} else if (id >= H_PIN_DN && id < H_PIN_DEL && (i = id - H_PIN_DN) < n - 1) {
		memcpy(tmp, ids[i], 160); memcpy(ids[i], ids[i + 1], 160); memcpy(ids[i + 1], tmp, 160);
	} else if (id >= H_PIN_UP && id < H_PIN_DN && (i = id - H_PIN_UP) > 0 && i < n) {
		memcpy(tmp, ids[i], 160); memcpy(ids[i], ids[i - 1], 160); memcpy(ids[i - 1], tmp, 160);
	} else return;
	pins_write(ids, n);
}
static void taskbar_click2(int id) {
	if (id == H_TB_HIDE) bar_int_set("autohide", !bar_int("autohide", 0));
	else if (id == H_TB_TRANS) bar_int_set("transparent", !bar_int("transparent", 0));
	else if (id == H_TB_LOCK) bar_int_set("locked", !bar_int("locked", 0));
	else if (id == H_TB_OP_M || id == H_TB_OP_P) {
		int o = bar_int("opacity", 75) + (id == H_TB_OP_P ? 5 : -5);
		bar_int_set("opacity", o < 10 ? 10 : o > 100 ? 100 : o);
	}
}
static int page_taskbar(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	char v[256];
	int pos = 0, align = 1, scr;
	bar_get("position", v, sizeof(v), "bottom");
	for (int k = 0; k < 4; k++) if (!strcmp(v, tb_pos[k])) pos = k;
	bar_get("layout", v, sizeof(v), "left");
	v[strcspn(v, " ")] = 0;
	for (int k = 0; k < 3; k++) if (!strcmp(v, tb_align[k])) align = k;
	bar_get("screens", v, sizeof(v), "all");
	scr = !strcmp(v, "main");
	static const char *scr_l[] = { "All displays", "Main display only" };
	int rh = 64;
	card(c, x0, y, cw, rh * 3);
	int ry = y;
	ry = choice_row(c, x0, ry, cw, "Taskbar position", "Screen edge it sticks to", tb_pos_l, 4, pos, H_TB_POS);
	paint_fill(c, x0 + 1, ry, cw - 2, 1, premul(t->menu_field_border, 1));
	ry = choice_row(c, x0, ry, cw, "Taskbar alignment", "Where the menu and the apps sit", tb_align_l, 3, align, H_TB_ALIGN);
	paint_fill(c, x0 + 1, ry, cw - 2, 1, premul(t->menu_field_border, 1));
	ry = choice_row(c, x0, ry, cw, "Show taskbar on", "The main one is picked on the Display page", scr_l, 2, scr, H_TB_SCREENS);
	text(c, S.font_small, "Right click the taskbar to hide, reorder or show its icons.", x0 + 4, ry + 24, x0 + cw, t->bar_fg2);
	y = ry + 64;
	text(c, S.font_semi, "Taskbar behaviors", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	bool trans = bar_int("transparent", 0);
	card(c, x0, y, cw, 64 * (trans ? 4 : 3));
	ry = toggle_row(c, x0, y, cw, "Automatically hide the taskbar", "Shows again when the pointer touches the screen edge",
		bar_int("autohide", 0), H_TB_HIDE);
	sep(c, x0, ry, cw);
	ry = toggle_row(c, x0, ry, cw, "Transparent taskbar", "Plain alpha, no blur: costs no GPU or CPU time", trans, H_TB_TRANS);
	if (trans) {
		sep(c, x0, ry, cw);
		snprintf(v, sizeof(v), "%d%%", bar_int("opacity", 75));
		ry = stepper(c, x0, ry, cw, "Opacity", "How solid the taskbar looks", v, H_TB_OP_M);
	}
	sep(c, x0, ry, cw);
	ry = toggle_row(c, x0, ry, cw, "Lock the taskbar", "Pinned apps can not be dragged to a new place", bar_int("locked", 0), H_TB_LOCK);
	y = ry + 32;
	y = desks_card(c, x0, y - 20, cw) + 32;
	text(c, S.font_semi, "Pinned apps", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	char ids[24][160];
	int n = pins_read(ids, 24);
	if (!n) {
		card(c, x0, y, cw, 64);
		text(c, S.font_small, "Nothing pinned. Right click an app on the taskbar or in the menu and pick Pin to taskbar.",
			x0 + 20, y + 36, x0 + cw - 20, t->bar_fg2);
		return y + 80;
	}
	card(c, x0, y, cw, 48 * n);
	for (int i = 0; i < n; i++) {
		int yy = y + i * 48;
		if (i) sep(c, x0, yy, cw);
		char name[128];
		pin_name(ids[i], name, sizeof(name));
		text(c, S.font, name, x0 + 20, yy + 29, x0 + cw - 200, t->bar_fg);
		button(c, x0 + cw - 20 - 80, yy + 8, 80, "Unpin", false, H_PIN_DEL + i);
		if (i < n - 1) button(c, x0 + cw - 20 - 80 - 8 - 40, yy + 8, 40, "v", false, H_PIN_DN + i);
		if (i > 0) button(c, x0 + cw - 20 - 80 - 8 - 40 - 8 - 40, yy + 8, 40, "^", false, H_PIN_UP + i);
	}
	text(c, S.font_small, "Drag the icons on the taskbar to reorder them too.", x0 + 4, y + 48 * n + 24, x0 + cw, t->bar_fg2);
	return y + 48 * n + 32;
}

/* ---------- Keyboard ---------- */
static const char *kb_lay[] = { "", "us", "us", "br", "pt", "es", "de", "fr", "gb" };
static const char *kb_var[] = { "", "", "intl", "", "", "", "", "", "" };
static const char *kb_lay_l[] = { "System default", "English (US)", "English (US, intl.)", "Portuguese (Brazil)",
	"Portuguese", "Spanish", "German", "French", "English (UK)" };
#define NLAY 9
static int conf_int(const char *k, int def) {
	char v[32];
	themefile_conf_get(S.conf, k, v, sizeof(v), "");
	return v[0] ? atoi(v) : def;
}
/* KDE kcminputrc value of key in [section] (same fallback as the compositor) */
static const char *kde_ini(const char *section, const char *key, char *out, size_t n) {
	const char *home = getenv("HOME"), *xc = getenv("XDG_CONFIG_HOME");
	char p[600], line[256];
	if (xc && *xc) snprintf(p, sizeof(p), "%s/kcminputrc", xc);
	else snprintf(p, sizeof(p), "%s/.config/kcminputrc", home ? home : "");
	FILE *f = fopen(p, "r");
	if (!f) return NULL;
	bool in = false, found = false;
	size_t kl = strlen(key), sl = strlen(section);
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '[') { in = !strncmp(line, section, sl) && line[sl] == '\n'; continue; }
		if (in && !strncmp(line, key, kl) && line[kl] == '=') {
			snprintf(out, n, "%s", line + kl + 1);
			out[strcspn(out, "\r\n")] = 0;
			found = true;
			break;
		}
	}
	fclose(f);
	return found ? out : NULL;
}
static int kde_kb(const char *key, int def) {
	char v[64];
	return kde_ini("[Keyboard]", key, v, sizeof(v)) ? atoi(v) : def;
}
static int kb_delay(void) { return conf_int("repeat_delay", kde_kb("RepeatDelay", 600)); }
static int kb_rate(void) { return conf_int("repeat_rate", kde_kb("RepeatRate", 25)); }
static int stepper(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub, const char *val, int idp) {
	const struct xde_theme *t = &S.theme;
	text(c, S.font, label, x0 + 20, y + 26, x0 + 400, t->bar_fg);
	text(c, S.font_small, sub, x0 + 20, y + 44, x0 + 400, t->bar_fg2);
	button(c, x0 + cw - 20 - 40, y + 16, 40, "+", false, idp + 1);
	int vw = 96;
	int tw = paint_text_width(S.font_semi, val);
	text(c, S.font_semi, val, x0 + cw - 20 - 40 - 8 - vw + (vw - tw) / 2, y + 32, x0 + cw, t->bar_fg);
	button(c, x0 + cw - 20 - 40 - 8 - vw - 8 - 40, y + 16, 40, "-", false, idp);
	return y + 64;
}
static const char *builtin_sc[][2] = {
	{ "Super", "Open the menu" }, { "Print", "Screenshot of an area (Flameshot style)" },
	{ "Shift+Print", "Screenshot of every screen" }, { "Super+Shift+S", "Screenshot of an area" },
	{ "Super+E", "File manager" }, { "Super+D", "Show desktop" }, { "Super+L", "Lock" },
	{ "Super+Arrows", "Snap, maximize, restore" }, { "Super+Ctrl+Left / Right", "Previous or next desktop" },
	{ "Super+Ctrl+1 to 9", "Go to that desktop" }, { "Super+Ctrl+Shift+...", "The same, taking the window along" }, { "Alt+Tab", "Switch windows" }, { "Alt+F4", "Close window" },
};
static int page_keyboard(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	char v[64];
	text(c, S.font_semi, "Typing", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	card(c, x0, y, cw, 64 * 3);
	snprintf(v, sizeof(v), "%d ms", kb_delay());
	int ry = stepper(c, x0, y, cw, "Repeat delay", "Time a key is held before it repeats", v, H_KB_DELAY_P);
	paint_fill(c, x0 + 1, ry, cw - 2, 1, premul(t->menu_field_border, 1));
	snprintf(v, sizeof(v), "%d /s", kb_rate());
	ry = stepper(c, x0, ry, cw, "Repeat rate", "Characters per second while held (0 = off)", v, H_KB_RATE_P);
	paint_fill(c, x0 + 1, ry, cw - 2, 1, premul(t->menu_field_border, 1));
	char lay[32], var[32];
	themefile_conf_get(S.conf, "kb_layout", lay, sizeof(lay), "");
	themefile_conf_get(S.conf, "kb_variant", var, sizeof(var), "");
	int cur = 0;
	for (int k = 0; k < NLAY; k++) if (!strcmp(lay, kb_lay[k]) && !strcmp(var, kb_var[k])) cur = k;
	text(c, S.font, "Layout", x0 + 20, ry + 26, x0 + 400, t->bar_fg);
	text(c, S.font_small, "Applies right away", x0 + 20, ry + 44, x0 + 400, t->bar_fg2);
	button(c, x0 + cw - 20 - 240, ry + 16, 240, kb_lay_l[cur], false, H_KB_LAYOUT);
	y += 64 * 3;
	y += 24;
	text(c, S.font_semi, "Custom shortcuts", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	int n = 0;
	char keys[16][320];
	int idx[16];
	for (int i = 1; i <= 16; i++) {
		char k[24];
		snprintf(k, sizeof(k), "shortcut%d", i);
		themefile_conf_get(S.conf, k, keys[n], sizeof(keys[n]), "");
		if (strchr(keys[n], ' ')) idx[n++] = i;
	}
	int h = n * 56 + (S.sc_adding ? 2 * 44 + 64 : 64);
	card(c, x0, y, cw, h);
	int ry2 = y;
	for (int i = 0; i < n; i++) {
		char *sp = strchr(keys[i], ' ');
		*sp = 0;
		look_field(c, x0 + 20, ry2 + 12, paint_text_width(S.font_semi, keys[i]) + 20, 32, t, false);
		text(c, S.font_semi, keys[i], x0 + 30, ry2 + 28, x0 + 300, t->bar_fg);
		text(c, S.font, sp + 1, x0 + 260, ry2 + 28, x0 + cw - 130, t->bar_fg2);
		button(c, x0 + cw - 20 - 96, ry2 + 12, 96, "Remove", false, H_SC_DEL + idx[i]);
		ry2 += 56;
		paint_fill(c, x0 + 1, ry2, cw - 2, 1, premul(t->menu_field_border, 1));
	}
	if (!S.sc_adding) button(c, x0 + 20, ry2 + 16, 160, "Add shortcut", true, H_SC_ADD);
	else {
		int fx = x0 + 200, fw = cw - 220;
		text(c, S.font, "Keys", x0 + 20, ry2 + 28, fx, t->bar_fg);
		field(c, fx, ry2 + 12, fw, F_SC_KEYS, "Super+Return   or   Ctrl+Alt+T");
		text(c, S.font, "Command", x0 + 20, ry2 + 72, fx, t->bar_fg);
		field(c, fx, ry2 + 56, fw, F_SC_CMD, "foot   or   firefox --private-window");
		button(c, x0 + cw - 20 - 96, ry2 + 100, 96, "Save", true, H_SC_SAVE);
		button(c, x0 + cw - 20 - 200, ry2 + 100, 96, "Cancel", false, H_SC_CANCEL);
		if (S.msg[0]) text(c, S.font_small, S.msg, x0 + 20, ry2 + 116, x0 + cw - 220, t->bar_fg2);
	}
	y += h + 24;
	text(c, S.font_semi, "Built in shortcuts", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	int nb = (int)(sizeof(builtin_sc) / sizeof(builtin_sc[0]));
	card(c, x0, y, cw, nb * 36 + 8);
	for (int i = 0; i < nb; i++) {
		text(c, S.font_semi, builtin_sc[i][0], x0 + 20, y + 22 + i * 36, x0 + 240, t->bar_fg);
		text(c, S.font, builtin_sc[i][1], x0 + 260, y + 22 + i * 36, x0 + cw - 20, t->bar_fg2);
	}
	return y + nb * 36 + 8 + 24;
}

/* ---------- Mouse & touchpad ---------- */
static double ms_num(const char *key, const char *kde_key, double def) {
	char v[64];
	themefile_conf_get(S.conf, key, v, sizeof(v), "");
	if (v[0]) return atof(v);
	if (kde_key && kde_ini("[Libinput][Defaults][Pointer]", kde_key, v, sizeof(v)))
		return !strcmp(v, "true") ? 1 : !strcmp(v, "false") ? 0 : atof(v);
	return def;
}
static int ms_speed(void) { return (int)lround(ms_num("mouse_speed", NULL, ms_num("", "PointerAcceleration", 0) * 100)); }
static bool ms_flat(void) {
	char v[16];
	themefile_conf_get(S.conf, "mouse_accel", v, sizeof(v), "");
	return v[0] ? !strcmp(v, "flat") : ms_num("", "PointerAccelerationProfile", 2) == 1;
}
static int ms_scroll(void) { return (int)lround(ms_num("scroll_speed", NULL, ms_num("", "ScrollFactor", 1) * 100)); }
static bool ms_flag(const char *k, const char *kde, bool def) { return ms_num(k, kde, def) != 0; }
static int cur_size(void) {
	char v[16];
	themefile_conf_get(S.conf, "cursor_size", v, sizeof(v), "");
	if (!v[0] && !kde_ini("[Mouse]", "cursorSize", v, sizeof(v))) return 24;
	int n = atoi(v);
	return n >= 16 && n <= 128 ? n : 24;
}
static void cur_theme(char *out, size_t n) {
	themefile_conf_get(S.conf, "cursor_theme", out, n, "");
	if (!out[0] && !kde_ini("[Mouse]", "cursorTheme", out, n)) out[0] = 0;
}
/* installed cursor themes: dirs with a cursors/ folder */
static int cursor_themes(char names[][64], int max) {
	const char *home = getenv("HOME");
	char dirs[3][512];
	snprintf(dirs[0], 512, "%s/.local/share/icons", home ? home : "");
	snprintf(dirs[1], 512, "%s/.icons", home ? home : "");
	snprintf(dirs[2], 512, "/usr/share/icons");
	int n = 0;
	for (int d = 0; d < 3; d++) {
		DIR *dir = opendir(dirs[d]);
		if (!dir) continue;
		struct dirent *e;
		while ((e = readdir(dir)) && n < max) {
			if (e->d_name[0] == '.' || strlen(e->d_name) >= 64) continue;
			char p[1600];
			snprintf(p, sizeof(p), "%s/%s/cursors", dirs[d], e->d_name);
			if (access(p, F_OK)) continue;
			bool dup = false;
			for (int k = 0; k < n; k++) dup |= !strcmp(names[k], e->d_name);
			if (!dup) snprintf(names[n++], 64, "%s", e->d_name);
		}
		closedir(dir);
	}
	for (int i = 1; i < n; i++) /* sorted, stable order for the cycle button */
		for (int k = i; k > 0 && strcasecmp(names[k - 1], names[k]) > 0; k--) {
			char t[64];
			memcpy(t, names[k], 64); memcpy(names[k], names[k - 1], 64); memcpy(names[k - 1], t, 64);
		}
	return n;
}
static int toggle_row(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub, bool on, int id) {
	const struct xde_theme *t = &S.theme;
	text(c, S.font, label, x0 + 20, y + (sub ? 26 : 32), x0 + cw - 80, t->bar_fg);
	if (sub) text(c, S.font_small, sub, x0 + 20, y + 44, x0 + cw - 80, t->bar_fg2);
	toggle(c, x0 + cw - 60, y + 22, on, S.hover == id);
	hit(x0 + cw - 70, y + 12, 60, 40, id);
	return y + 64;
}
static void sep(struct canvas *c, int x0, int y, int cw) { paint_fill(c, x0 + 1, y, cw - 2, 1, premul(S.theme.menu_field_border, 1)); }
static int page_mouse(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	char v[64];
	text(c, S.font_semi, "Mouse", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	card(c, x0, y, cw, 64 * 5);
	static const char *hand_l[] = { "Left", "Right" }, *acc_l[] = { "Flat (raw, for games)", "Adaptive" };
	int ry = choice_row(c, x0, y, cw, "Primary mouse button", NULL, hand_l, 2, ms_flag("mouse_left_handed", "LeftHanded", 0), H_MS_HAND);
	sep(c, x0, ry, cw);
	int sp = ms_speed();
	snprintf(v, sizeof(v), "%s%d", sp > 0 ? "+" : "", sp);
	ry = stepper(c, x0, ry, cw, "Pointer speed", "-100 slowest, 0 default, +100 fastest", v, H_MS_SPEED_P);
	sep(c, x0, ry, cw);
	ry = choice_row(c, x0, ry, cw, "Acceleration", "Flat: no acceleration", acc_l, 2, !ms_flat(), H_MS_ACCEL);
	sep(c, x0, ry, cw);
	snprintf(v, sizeof(v), "%d%%", ms_scroll());
	ry = stepper(c, x0, ry, cw, "Scroll speed", "How far one wheel step scrolls", v, H_MS_SCROLL_P);
	sep(c, x0, ry, cw);
	ry = toggle_row(c, x0, ry, cw, "Natural scrolling", "Content follows the wheel, like a phone", ms_flag("mouse_natural", "NaturalScroll", 0), H_MS_NATURAL);
	y = ry + 24;
	text(c, S.font_semi, "Touchpad", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	card(c, x0, y, cw, 64 * 3);
	ry = toggle_row(c, x0, y, cw, "Tap to click", "A light tap is a click", ms_flag("tp_tap", NULL, 1), H_TP_TAP);
	sep(c, x0, ry, cw);
	ry = toggle_row(c, x0, ry, cw, "Natural scrolling", "Two finger scroll moves the content", ms_flag("tp_natural", NULL, 1), H_TP_NATURAL);
	sep(c, x0, ry, cw);
	ry = toggle_row(c, x0, ry, cw, "Ignore touchpad while typing", NULL, ms_flag("tp_dwt", NULL, 1), H_TP_DWT);
	y = ry + 24;
	text(c, S.font_semi, "Cursor", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	card(c, x0, y, cw, 64 * 2);
	static const char *size_l[] = { "24", "32", "48", "64" };
	static const int sizes[] = { 24, 32, 48, 64 };
	int cs = cur_size(), sel = 0;
	for (int k = 0; k < 4; k++) if (sizes[k] == cs) sel = k;
	ry = choice_row(c, x0, y, cw, "Cursor size", "Apps opened from now on follow it", size_l, 4, sel, H_CUR_SIZE);
	sep(c, x0, ry, cw);
	char th[64];
	cur_theme(th, sizeof(th));
	text(c, S.font, "Cursor theme", x0 + 20, ry + 26, x0 + 400, t->bar_fg);
	text(c, S.font_small, "Click to switch between the installed themes", x0 + 20, ry + 44, x0 + 400, t->bar_fg2);
	button(c, x0 + cw - 20 - 240, ry + 16, 240, th[0] ? th : "Default", false, H_CUR_THEME);
	return ry + 64 + 24;
}
static bool mouse_click(int id) {
	char v[32];
	if (id == H_MS_HAND || id == H_MS_HAND + 1) themefile_conf_set(S.conf, "mouse_left_handed", id == H_MS_HAND ? "0" : "1");
	else if (id == H_MS_SPEED_P || id == H_MS_SPEED_N) {
		int sp = ms_speed() + (id == H_MS_SPEED_N ? 10 : -10);
		snprintf(v, sizeof(v), "%d", sp < -100 ? -100 : sp > 100 ? 100 : sp);
		themefile_conf_set(S.conf, "mouse_speed", v);
	} else if (id == H_MS_ACCEL || id == H_MS_ACCEL + 1) themefile_conf_set(S.conf, "mouse_accel", id == H_MS_ACCEL ? "flat" : "adaptive");
	else if (id == H_MS_SCROLL_P || id == H_MS_SCROLL_N) {
		int sc = ms_scroll() + (id == H_MS_SCROLL_N ? 25 : -25);
		snprintf(v, sizeof(v), "%d", sc < 25 ? 25 : sc > 500 ? 500 : sc);
		themefile_conf_set(S.conf, "scroll_speed", v);
	} else if (id == H_MS_NATURAL) themefile_conf_set(S.conf, "mouse_natural", ms_flag("mouse_natural", "NaturalScroll", 0) ? "0" : "1");
	else if (id == H_TP_TAP) themefile_conf_set(S.conf, "tp_tap", ms_flag("tp_tap", NULL, 1) ? "0" : "1");
	else if (id == H_TP_NATURAL) themefile_conf_set(S.conf, "tp_natural", ms_flag("tp_natural", NULL, 1) ? "0" : "1");
	else if (id == H_TP_DWT) themefile_conf_set(S.conf, "tp_dwt", ms_flag("tp_dwt", NULL, 1) ? "0" : "1");
	else if (id >= H_CUR_SIZE && id < H_CUR_SIZE + 4) {
		static const char *sz[] = { "24", "32", "48", "64" };
		themefile_conf_set(S.conf, "cursor_size", sz[id - H_CUR_SIZE]);
	} else if (id == H_CUR_THEME) {
		char names[48][64], cur[64];
		int n = cursor_themes(names, 48), at = -1;
		cur_theme(cur, sizeof(cur));
		for (int k = 0; k < n; k++) if (!strcmp(names[k], cur)) at = k;
		if (n) themefile_conf_set(S.conf, "cursor_theme", names[(at + 1) % n]);
	} else return false;
	return true;
}

static bool valid_combo(const char *s) {
	char b[128];
	snprintf(b, sizeof(b), "%s", s);
	bool key = false;
	for (char *t = strtok(b, "+"); t; t = strtok(NULL, "+")) {
		if (!strcasecmp(t, "Super") || !strcasecmp(t, "Meta") || !strcasecmp(t, "Win") || !strcasecmp(t, "Ctrl") ||
				!strcasecmp(t, "Control") || !strcasecmp(t, "Alt") || !strcasecmp(t, "Shift")) continue;
		if (key || xkb_keysym_from_name(t, XKB_KEYSYM_CASE_INSENSITIVE) == XKB_KEY_NoSymbol) return false;
		key = true;
	}
	return key && !strchr(s, ' ');
}
static void sc_save(void) {
	if (!valid_combo(S.fb[F_SC_KEYS])) { snprintf(S.msg, sizeof(S.msg), "Unknown keys. Example: Super+Shift+T"); return; }
	if (!S.fb[F_SC_CMD][0]) { snprintf(S.msg, sizeof(S.msg), "Type the command to run"); return; }
	for (int i = 1; i <= 16; i++) {
		char k[24], v[320];
		snprintf(k, sizeof(k), "shortcut%d", i);
		themefile_conf_get(S.conf, k, v, sizeof(v), "");
		if (strchr(v, ' ')) continue;
		snprintf(v, sizeof(v), "%s %s", S.fb[F_SC_KEYS], S.fb[F_SC_CMD]);
		themefile_conf_set(S.conf, k, v);
		S.sc_adding = false; S.field = -1; S.msg[0] = 0;
		S.fb[F_SC_KEYS][0] = S.fb[F_SC_CMD][0] = 0;
		return;
	}
	snprintf(S.msg, sizeof(S.msg), "16 shortcuts at most");
}
static int ip_card(struct canvas *c, int x0, int y, int cw, const char *name, const char *path);
static void ip_open(const char *path, bool known) {
	struct net_ipv4 cur;
	if (!path || !net_conn_get_ipv4(path, &cur)) return;
	snprintf(S.ip_path, sizeof(S.ip_path), "%s", path);
	S.ip_known = known;
	S.ip_edit = true;
	S.ipcur = cur;
	S.ipcur_ok = true;
	S.ip_manual = cur.manual;
	S.ip6_off = cur.ip6_off;
	snprintf(S.fb[F_ADDR], 160, "%s", cur.addr);
	snprintf(S.fb[F_PREFIX], 160, "%d", cur.prefix ? cur.prefix : 24);
	snprintf(S.fb[F_GW], 160, "%s", cur.gw);
	snprintf(S.fb[F_DNS], 160, "%s", cur.dns);
	S.msg[0] = 0;
	S.field = -1;
}
static void ip_save(void) {
	struct net_ipv4 in = { .manual = S.ip_manual, .prefix = atoi(S.fb[F_PREFIX]), .ip6_off = S.ip6_off };
	snprintf(in.addr, sizeof(in.addr), "%s", S.fb[F_ADDR]);
	snprintf(in.gw, sizeof(in.gw), "%s", S.fb[F_GW]);
	snprintf(in.dns, sizeof(in.dns), "%s", S.fb[F_DNS]);
	if (!net_conn_set_ipv4(S.ip_path, &in)) {
		snprintf(S.msg, sizeof(S.msg), "Check the addresses (IPv4 like 192.168.0.10)");
		return;
	}
	S.ip_edit = false; S.field = -1;
	snprintf(S.msg, sizeof(S.msg), "Saved");
}
static void hidden_go(void);
static void hotspot_go(void);
static void field_submit(void) {
	if (S.field == F_SC_KEYS || S.field == F_SC_CMD) sc_save();
	else if (S.field >= F_ADDR && S.field <= F_DNS) ip_save();
	else if (S.field == F_HSSID || S.field == F_HPSK) hidden_go();
	else if (S.field == F_HOT_SSID || S.field == F_HOT_PSK) hotspot_go();
	else if (S.field == F_SEARCH) { /* opens the first page found */
		int f[NPAGES], n = nav_filter(f);
		if (!n || !S.fb[F_SEARCH][0]) return;
		S.fb[F_SEARCH][0] = 0;
		S.field = -1;
		set_page(f[0]);
	}
}

/* ---------- Network: Wi-Fi properties, hidden network, hotspot, known networks ---------- */

static int wifi_more(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	if (!net_has_wifi()) return y;
	struct net_wired_info *w = &S.wfinfo;
	if (net_kind() == NET_WIFI && w->ssid[0] && !net_hotspot_on()) {
		text(c, S.font_semi, "Wi-Fi properties", x0 + 4, y, x0 + cw, t->bar_fg);
		y += 16;
		card(c, x0, y, cw, 5 * 30 + 24);
		char band[48] = "", sig[16], spd[32] = "";
		if (w->freq) snprintf(band, sizeof(band), "%s (%u MHz)", w->freq >= 5925 ? "6 GHz" : w->freq >= 4900 ? "5 GHz" : "2.4 GHz", w->freq);
		snprintf(sig, sizeof(sig), "%u%%", w->strength);
		if (w->speed) snprintf(spd, sizeof(spd), "%u Mb/s", w->speed);
		int col = (cw - 40) / 2, ry = y + 12;
		ry = kv_row(c, x0 + 20, ry, col, "Network name", w->ssid);
		ry = kv_row(c, x0 + 20, ry, col, "Security", w->sec);
		ry = kv_row(c, x0 + 20, ry, col, "IPv4 address", w->ip4);
		ry = kv_row(c, x0 + 20, ry, col, "Gateway", w->gw4);
		kv_row(c, x0 + 20, ry, col, "DNS servers", w->dns);
		ry = y + 12;
		ry = kv_row(c, x0 + 20 + col, ry, col, "Band", band);
		ry = kv_row(c, x0 + 20 + col, ry, col, "Signal", sig);
		ry = kv_row(c, x0 + 20 + col, ry, col, "Link speed", spd);
		ry = kv_row(c, x0 + 20 + col, ry, col, "IPv6 address", w->ip6);
		kv_row(c, x0 + 20 + col, ry, col, "MAC address", w->mac);
		y += 5 * 30 + 24 + 24;
	}
	if (!net_wifi_enabled()) return y;
	/* hidden network */
	int hh = S.hid_open ? 64 + 2 * 44 + 48 : 64;
	card(c, x0, y, cw, hh);
	text(c, S.font, "Hidden network", x0 + 20, y + 26, x0 + cw - 160, t->bar_fg);
	text(c, S.font_small, "Join a network that does not show its name", x0 + 20, y + 44, x0 + cw - 160, t->bar_fg2);
	if (!S.hid_open) button(c, x0 + cw - 20 - 96, y + 16, 96, "Add", false, H_HID_OPEN);
	else {
		int fy = y + 64, lx = x0 + 20, fx = x0 + 200, fw = cw - 220;
		text(c, S.font, "Network name", lx, fy + 16, fx, t->bar_fg); field(c, fx, fy, fw, F_HSSID, "SSID"); fy += 44;
		text(c, S.font, "Security key", lx, fy + 16, fx, t->bar_fg); field(c, fx, fy, fw, F_HPSK, "Empty for an open network"); fy += 44;
		button(c, x0 + cw - 20 - 96, fy + 4, 96, "Connect", true, H_HID_GO);
		button(c, x0 + cw - 20 - 96 - 8 - 96, fy + 4, 96, "Cancel", false, H_HID_CANCEL);
		if (S.msg[0]) text(c, S.font_small, S.msg, lx, fy + 20, x0 + cw - 220, t->bar_fg2);
	}
	y += hh + 12;
	/* mobile hotspot */
	bool on = net_hotspot_on();
	card(c, x0, y, cw, 64 + 2 * 44 + 8);
	text(c, S.font, "Mobile hotspot", x0 + 20, y + 26, x0 + cw - 100, t->bar_fg);
	text(c, S.font_small, on ? "On: other devices can join with the name and password below" :
		"Share this PC's connection over Wi-Fi (needs a card that can do AP mode)", x0 + 20, y + 44, x0 + cw - 100, t->bar_fg2);
	toggle(c, x0 + cw - 60, y + 22, on, S.hover == H_HOT);
	hit(x0 + cw - 64, y + 18, 48, 28, H_HOT);
	int fy = y + 64, lx = x0 + 20, fx = x0 + 200, fw = cw - 220;
	text(c, S.font, "Network name", lx, fy + 16, fx, t->bar_fg); field(c, fx, fy, fw, F_HOT_SSID, "Name"); fy += 44;
	text(c, S.font, "Password", lx, fy + 16, fx, t->bar_fg); field(c, fx, fy, fw, F_HOT_PSK, "8 to 63 characters");
	return y + 64 + 2 * 44 + 8 + 24;
}

static const char *type_label(const char *ty) {
	return !strcmp(ty, "802-11-wireless") ? "Wi-Fi" : !strcmp(ty, "802-3-ethernet") ? "Ethernet" :
		!strcmp(ty, "vpn") ? "VPN" : !strcmp(ty, "wireguard") ? "WireGuard" : !strcmp(ty, "gsm") ? "Mobile broadband" :
		!strcmp(ty, "bluetooth") ? "Bluetooth" : !strcmp(ty, "bridge") ? "Bridge" : !strcmp(ty, "tun") ? "Tunnel" : ty;
}
/* every saved profile: connect, connect automatically, IP settings, forget */
static int known_nets(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	int n = net_nconn() < 64 ? net_nconn() : 64;
	if (!n) return y;
	text(c, S.font_semi, "Known networks", x0 + 4, y, x0 + cw, t->bar_fg);
	y += 16;
	int rows_h = n * 64;
	card(c, x0, y, cw, rows_h);
	int ry = y;
	for (int i = 0; i < n; i++) {
		const struct net_conn *k = net_conn(i);
		if (i) sep(c, x0, ry, cw);
		if (S.hover == H_KN_CONN + i) look_hover(c, x0 + 4, ry + 4, cw / 2 - 8, 56, t);
		text(c, S.font, k->id, x0 + 20, ry + 26, x0 + cw / 2, t->bar_fg);
		char sub[96];
		snprintf(sub, sizeof(sub), "%s, %s", type_label(k->type), k->active[0] ? "connected (click to disconnect)" : "click to connect");
		text(c, S.font_small, sub, x0 + 20, ry + 44, x0 + cw / 2, k->active[0] ? t->link : t->bar_fg2);
		hit(x0 + 4, ry + 4, cw / 2 - 8, 56, H_KN_CONN + i);
		int bx = x0 + cw - 20 - 84;
		button(c, bx, ry + 16, 84, "Forget", false, H_KN_FORGET + i);
		bool ipok = strcmp(k->type, "vpn") && strcmp(k->type, "wireguard");
		if (ipok) { bx -= 8 + 104; button(c, bx, ry + 16, 104, "IP settings", false, H_KN_IP + i); }
		bx -= 8 + 44;
		toggle(c, bx, ry + 22, k->autoconnect, S.hover == H_KN_AUTO + i);
		hit(bx - 4, ry + 18, 48, 28, H_KN_AUTO + i);
		int aw = paint_text_width(S.font_small, "Auto connect");
		text(c, S.font_small, "Auto connect", bx - 8 - aw, ry + 36, bx, t->bar_fg2);
		ry += 64;
	}
	y = ry + 12;
	/* the editor of the profile picked with IP settings */
	if (S.ip_edit && S.ip_known) {
		const char *name = "";
		for (int i = 0; i < n; i++) if (!strcmp(net_conn(i)->path, S.ip_path)) name = net_conn(i)->id;
		y = ip_card(c, x0, y, cw, name, S.ip_path) + 12;
	}
	return y + 12;
}

static void hidden_go(void) {
	if (!net_connect_hidden(S.fb[F_HSSID], S.fb[F_HPSK])) {
		snprintf(S.msg, sizeof(S.msg), "Name 1 to 32 characters, key 8 to 63 (or empty)");
		return;
	}
	S.hid_open = false;
	S.field = -1;
	explicit_bzero(S.fb[F_HPSK], sizeof(S.fb[F_HPSK]));
	S.fb[F_HSSID][0] = 0;
	snprintf(S.msg, sizeof(S.msg), "Connecting");
}
static void hotspot_go(void) {
	if (!net_hotspot(true, S.fb[F_HOT_SSID], S.fb[F_HOT_PSK]))
		snprintf(S.msg, sizeof(S.msg), "Hotspot needs a name and a password of 8 to 63 characters");
	S.field = -1;
}
static void hotspot_defaults(void) {
	if (S.fb[F_HOT_SSID][0]) return;
	char host[64] = "PC";
	gethostname(host, sizeof(host) - 1);
	snprintf(S.fb[F_HOT_SSID], 160, "Xplora %s", host);
	/* random password, easy to read aloud: no 0/O, 1/l */
	static const char al[] = "abcdefghjkmnpqrstuvwxyz23456789";
	unsigned char rnd[10];
	FILE *f = fopen("/dev/urandom", "rb");
	if (!f || fread(rnd, 1, sizeof(rnd), f) != sizeof(rnd)) for (int i = 0; i < 10; i++) rnd[i] = (unsigned char)(rand() ^ getpid());
	if (f) fclose(f);
	for (int i = 0; i < 10; i++) S.fb[F_HOT_PSK][i] = al[rnd[i] % (sizeof(al) - 1)];
	S.fb[F_HOT_PSK][10] = 0;
}
static bool net_click(int id) {
	int i;
	if (id == H_HID_OPEN) { S.hid_open = true; S.field = F_HSSID; S.msg[0] = 0; }
	else if (id == H_HID_GO) hidden_go();
	else if (id == H_HID_CANCEL) { S.hid_open = false; S.field = -1; S.msg[0] = 0; }
	else if (id == H_HOT) {
		if (net_hotspot_on()) net_hotspot(false, NULL, NULL);
		else hotspot_go();
	} else if (id >= H_KN_CONN && id < H_KN_CONN + 64) net_conn_toggle(id - H_KN_CONN);
	else if (id >= H_KN_AUTO && id < H_KN_AUTO + 64 && net_conn(i = id - H_KN_AUTO))
		net_conn_set_autoconnect(net_conn(i)->path, !net_conn(i)->autoconnect);
	else if (id >= H_KN_IP && id < H_KN_IP + 64 && net_conn(i = id - H_KN_IP)) ip_open(net_conn(i)->path, true);
	else if (id >= H_KN_FORGET && id < H_KN_FORGET + 64 && net_conn(i = id - H_KN_FORGET)) {
		if (S.ip_edit && !strcmp(S.ip_path, net_conn(i)->path)) S.ip_edit = false;
		net_conn_forget(net_conn(i)->path);
	} else return false;
	return true;
}

/* ---------- Accounts, lock screen picture, Clipboard ---------- */

#define FACE_PX 256
/* the greeter runs as its own user and can not read private homes: a sticky,
 * world writable dir holds NAME.face, NAME.lock and NAME.theme, trusted by owner uid */
static const char *pub_dir(void) {
	const char *d = getenv("XDE_USERS_DIR");
	return d && *d ? d : "/var/lib/xplora-de/users";
}
static const char *me(void) {
	struct passwd *pw = getpwuid(getuid());
	return pw ? pw->pw_name : "user";
}
static const char *home_dir(void) {
	const char *h = getenv("HOME");
	if (h && *h) return h;
	struct passwd *pw = getpwuid(getuid());
	return pw ? pw->pw_dir : "/tmp";
}
/* copy src to the public dir as NAME.kind (src NULL removes it); quiet when the dir is missing */
static void publish(const char *src, const char *kind) {
	char dst[600], tmp[640];
	snprintf(dst, sizeof(dst), "%s/%s.%s", pub_dir(), me(), kind);
	if (access(pub_dir(), W_OK) < 0) return;
	if (!src) { unlink(dst); return; }
	struct stat ss, ds;
	if (stat(src, &ss) < 0 || !S_ISREG(ss.st_mode) || ss.st_size > (64 << 20)) { unlink(dst); return; }
	/* same picture already there: nothing to copy */
	if (lstat(dst, &ds) == 0 && S_ISREG(ds.st_mode) && ds.st_uid == getuid() && ds.st_size == ss.st_size &&
		ds.st_mtime >= ss.st_mtime) return;
	snprintf(tmp, sizeof(tmp), "%s.%d.tmp", dst, (int)getpid());
	int in = open(src, O_RDONLY | O_CLOEXEC), out = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	bool ok = in >= 0 && out >= 0;
	char b[65536];
	ssize_t n;
	while (ok && (n = read(in, b, sizeof(b))) > 0) ok = write(out, b, n) == n;
	if (in >= 0) close(in);
	if (out >= 0) { fchmod(out, 0644); if (close(out) < 0) ok = false; }
	if (ok && rename(tmp, dst) == 0) return;
	unlink(tmp);
}
static void face_load(void) {
	free(S.face);
	S.face = NULL;
	char p[600];
	snprintf(p, sizeof(p), "%s/.face", home_dir());
	int iw, ih;
	uint32_t *src = image_load(p, &iw, &ih, FACE_PX);
	if (!src) {
		snprintf(p, sizeof(p), "/var/lib/AccountsService/icons/%s", me());
		src = image_load(p, &iw, &ih, FACE_PX);
	}
	if (!src) return;
	S.face = cover(src, iw, ih, FACE_PX, FACE_PX);
	free(src);
}
/* ~/.face (what SDDM, GDM and KDE read too) as a 256 px PNG, then the public copy */
static bool face_set(const char *path) {
	int iw, ih;
	uint32_t *src = image_load(path, &iw, &ih, FACE_PX);
	if (!src) { snprintf(S.msg, sizeof(S.msg), "Could not open that picture"); return false; }
	uint32_t *f = cover(src, iw, ih, FACE_PX, FACE_PX);
	free(src);
	if (!f) return false;
	char p[600], tmp[640];
	snprintf(p, sizeof(p), "%s/.face", home_dir());
	snprintf(tmp, sizeof(tmp), "%s.tmp", p);
	png_image img = { .version = PNG_IMAGE_VERSION, .width = FACE_PX, .height = FACE_PX, .format = PNG_FORMAT_BGRA };
	bool ok = png_image_write_to_file(&img, tmp, 0, f, FACE_PX * 4, NULL) && rename(tmp, p) == 0;
	free(f);
	if (!ok) { unlink(tmp); snprintf(S.msg, sizeof(S.msg), "Could not save ~/.face"); return false; }
	publish(p, "face");
	S.msg[0] = 0;
	face_load();
	return true;
}
static void face_remove(void) {
	char p[600];
	snprintf(p, sizeof(p), "%s/.face", home_dir());
	unlink(p);
	publish(NULL, "face");
	face_load();
}
/* the picture the lock and sign in screens show for this user */
static void lock_publish(void) {
	const char *p = S.lockw[0] ? S.lockw : S.wall;
	publish(*p && strcmp(p, "none") ? p : NULL, "lock");
}
/* the theme of the sign in screen follows the user too: one line, "theme = NAME" */
static void theme_publish(void) {
	char dst[600], tmp[640], name[64];
	snprintf(dst, sizeof(dst), "%s/%s.theme", pub_dir(), me());
	if (access(pub_dir(), W_OK) < 0) return;
	themefile_conf_get(S.conf, "theme", name, sizeof(name), "dark");
	struct stat st;
	char old[64] = "";
	if (lstat(dst, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == getuid()) themefile_conf_get(dst, "theme", old, sizeof(old), "");
	if (!strcmp(old, name)) return;
	snprintf(tmp, sizeof(tmp), "%s.%d.tmp", dst, (int)getpid());
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0) return;
	fchmod(fd, 0644);
	bool ok = dprintf(fd, "theme = %s\n", name) > 0;
	if (close(fd) < 0 || !ok || rename(tmp, dst) < 0) unlink(tmp);
}
static void lock_set(const char *path) {
	themefile_conf_set(S.conf, "lock_wallpaper", path);
	load_look();
	lock_publish();
}

/* round avatar: the photo, or the initial on bg */
static void avatar(struct canvas *c, int cx, int cy, int r, uint32_t bg) {
	if (!S.face) {
		paint_rrect(c, cx - r, cy - r, 2 * r, 2 * r, r, bg);
		const char *user = getenv("USER");
		if (!user || !*user) user = me();
		char ini[4] = { user && user[0] ? (char)(user[0] & ~0x20) : 'U', 0 };
		struct fcft_font *f = r >= 28 ? S.font_big : S.font_semi;
		int iw = paint_text_width(f, ini);
		text(c, f, ini, cx - iw / 2, cy + (r >= 28 ? 0 : 0), cx + r, look_on_accent(&S.theme));
		return;
	}
	int W = paint_pw(c), H = paint_ph(c);
	cx = paint_at(c, cx); cy = paint_at(c, cy); r = paint_at(c, r);
	for (int y = -r; y <= r; y++)
		for (int x = -r; x <= r; x++) {
			float d = r - sqrtf((float)(x * x + y * y));
			if (d <= -1) continue;
			int px = cx + x, py = cy + y;
			if (px < 0 || py < 0 || px >= W || py >= H) continue;
			int fx = (x + r) * FACE_PX / (2 * r + 1), fy = (y + r) * FACE_PX / (2 * r + 1);
			uint32_t *p = &c->px[(size_t)py * W + px];
			*p = over(premul(S.face[fy * FACE_PX + fx] | 0xff000000, d >= 0 ? 1 : 1 + d), *p);
		}
}
static void draw_thumb(struct canvas *c, int tx, int ty, const uint32_t *px) {
	paint_image(c, tx, ty, TH_W, TH_H, px, TH_W, TH_H);
}
/* a labelled solid tile in a thumbnail grid */
static void label_tile(struct canvas *c, int tx, int ty, const char *l, uint32_t bg) {
	paint_rrect(c, tx, ty, TH_W, TH_H, 4, bg);
	int lw = paint_text_width(S.font, l);
	text(c, S.font, l, tx + (TH_W - lw) / 2, ty + TH_H / 2, tx + TH_W, S.theme.bar_fg);
}
static void sel_frame(struct canvas *c, int tx, int ty, bool sel, int id) {
	pick_frame(c, tx, ty, TH_W, TH_H, sel, S.hover == id);
}

/* ---- portal file chooser (whatever backend the session has: KDE, GTK, ...) ---- */
static int uri_to_path(const char *uri, char *out, size_t cap) {
	if (strncmp(uri, "file://", 7)) return 0;
	const char *s = uri + 7;
	size_t n = 0;
	while (*s && n + 1 < cap) {
		if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
			char h[3] = { s[1], s[2], 0 };
			out[n++] = (char)strtol(h, NULL, 16);
			s += 3;
		} else out[n++] = *s++;
	}
	out[n] = 0;
	return n > 0;
}
static void apply_pick(int target, const char *path) {
	if (target == H_FACE_BROWSE) face_set(path);
	else lock_set(path);
	redraw();
}
static int pick_resp(sd_bus_message *m, void *u, sd_bus_error *e) {
	uint32_t code = 1;
	int target = S.pick_target;
	S.pick_slot = sd_bus_slot_unref(S.pick_slot);
	if (sd_bus_message_read(m, "u", &code) < 0 || code != 0) return 0;
	if (sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) return 0;
	while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
		const char *k;
		if (sd_bus_message_read(m, "s", &k) < 0) return 0;
		if (strcmp(k, "uris")) { sd_bus_message_skip(m, "v"); sd_bus_message_exit_container(m); continue; }
		const char *uri;
		char path[512];
		if (sd_bus_message_enter_container(m, 'v', "as") > 0 && sd_bus_message_enter_container(m, 'a', "s") > 0 &&
			sd_bus_message_read(m, "s", &uri) > 0 && uri_to_path(uri, path, sizeof(path)))
			apply_pick(target, path);
		return 0;
	}
	return 0;
}
static int pick_reply(sd_bus_message *m, void *u, sd_bus_error *e) {
	if (sd_bus_message_is_method_error(m, NULL)) {
		S.pick_slot = sd_bus_slot_unref(S.pick_slot);
		snprintf(S.msg, sizeof(S.msg), "No file picker: install xdg-desktop-portal-kde or -gtk");
		redraw();
	}
	return 0;
}
static void pick_file(int target) {
	if (!S.ubus && sd_bus_open_user(&S.ubus) < 0) {
		S.ubus = NULL;
		snprintf(S.msg, sizeof(S.msg), "No session bus for the file picker");
		return;
	}
	const char *uniq = NULL;
	if (sd_bus_get_unique_name(S.ubus, &uniq) < 0 || !uniq) return;
	static int ntok;
	char snd[96], tok[32], req[256];
	snprintf(snd, sizeof(snd), "%s", uniq + 1);
	for (char *q = snd; *q; q++) if (*q == '.') *q = '_';
	snprintf(tok, sizeof(tok), "xde%d_%d", (int)getpid(), ++ntok);
	snprintf(req, sizeof(req), "/org/freedesktop/portal/desktop/request/%s/%s", snd, tok);
	S.pick_slot = sd_bus_slot_unref(S.pick_slot);
	/* subscribe before the call: the answer may come before the reply */
	if (sd_bus_match_signal(S.ubus, &S.pick_slot, NULL, req, "org.freedesktop.portal.Request", "Response",
			pick_resp, NULL) < 0) return;
	S.pick_target = target;
	sd_bus_message *m = NULL;
	int r = sd_bus_message_new_method_call(S.ubus, &m, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
		"org.freedesktop.portal.FileChooser", "OpenFile");
	if (r >= 0) r = sd_bus_message_append(m, "ss", "", target == H_FACE_BROWSE ? "Choose your photo" : "Choose a lock screen picture");
	if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
	if (r >= 0) r = sd_bus_message_append(m, "{sv}", "handle_token", "s", tok);
	if (r >= 0) r = sd_bus_message_append(m, "{sv}", "modal", "b", 1);
	if (r >= 0) r = sd_bus_message_open_container(m, 'e', "sv");
	if (r >= 0) r = sd_bus_message_append(m, "s", "filters");
	if (r >= 0) r = sd_bus_message_open_container(m, 'v', "a(sa(us))");
	if (r >= 0) r = sd_bus_message_append(m, "a(sa(us))", 1, "Pictures", 2, 1, "image/png", 1, "image/jpeg");
	if (r >= 0) r = sd_bus_message_close_container(m);
	if (r >= 0) r = sd_bus_message_close_container(m);
	if (r >= 0) r = sd_bus_message_close_container(m);
	if (r >= 0) r = sd_bus_call_async(S.ubus, NULL, m, pick_reply, NULL, 0);
	sd_bus_message_unref(m);
	if (r < 0) { S.pick_slot = sd_bus_slot_unref(S.pick_slot); snprintf(S.msg, sizeof(S.msg), "File picker failed"); }
	else S.msg[0] = 0;
}

static int page_lockpic(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	int cols = (cw - 40 + 12) / (TH_W + 12);
	if (cols < 1) cols = 1;
	int n = S.nthumbs + 2, rows = (n + cols - 1) / cols;
	int ch = 72 + rows * (TH_H + 12) + 52;
	card(c, x0, y, cw, ch);
	text(c, S.font_semi, "Lock screen", x0 + 20, y + 26, x0 + cw, t->bar_fg);
	text(c, S.font_small, "Picture of the lock screen and the sign in screen at startup", x0 + 20, y + 46, x0 + cw, t->bar_fg2);
	bool custom = S.lockw[0] && strcmp(S.lockw, "none");
	for (int i = 0; i < n; i++) {
		int tx = x0 + 20 + (i % cols) * (TH_W + 12), ty = y + 64 + (i / cols) * (TH_H + 12);
		if (i == 0) {
			sel_frame(c, tx, ty, !S.lockw[0], H_LOCKW - 1);
			const struct thumb *w = NULL;
			for (int k = 0; k < S.nthumbs; k++) if (!strcmp(S.thumbs[k].path, S.wall)) w = &S.thumbs[k];
			if (w && w->px) {
				draw_thumb(c, tx, ty, w->px);
				paint_rrect(c, tx, ty + TH_H - 24, TH_W, 24, 0, 0x90000000);
				text(c, S.font_small, "Same as desktop", tx + 8, ty + TH_H - 8, tx + TH_W, 0xffffffff);
			} else label_tile(c, tx, ty, "Same as desktop", t->desktop);
			hit(tx, ty, TH_W, TH_H, H_LOCKW - 1);
		} else if (i == 1) {
			sel_frame(c, tx, ty, !strcmp(S.lockw, "none"), H_LOCK_NONE);
			label_tile(c, tx, ty, "Theme colors", look_mix(t->desktop, t->menu_bg, 0.5f));
			hit(tx, ty, TH_W, TH_H, H_LOCK_NONE);
		} else {
			const struct thumb *th = &S.thumbs[i - 2];
			sel_frame(c, tx, ty, custom && !strcmp(S.lockw, th->path), H_LOCKW + i - 2);
			if (th->px) draw_thumb(c, tx, ty, th->px);
			else label_tile(c, tx, ty, "?", t->desktop);
			hit(tx, ty, TH_W, TH_H, H_LOCKW + i - 2);
		}
	}
	int by = y + 64 + rows * (TH_H + 12) + 4;
	button(c, x0 + 20, by, 150, "Browse photos", false, H_LOCK_BROWSE);
	if (custom) {
		const char *b = strrchr(S.lockw, '/');
		text(c, S.font_small, b ? b + 1 : S.lockw, x0 + 186, by + 20, x0 + cw - 20, t->bar_fg2);
	}
	if (S.msg[0] && S.pick_target == H_LOCK_BROWSE) text(c, S.font_small, S.msg, x0 + 186, by + 20, x0 + cw - 20, t->bar_fg2);
	return y + ch;
}

static int page_account(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	card(c, x0, y, cw, 140);
	avatar(c, x0 + 20 + 50, y + 70, 50, t->accent);
	struct passwd *pw = getpwuid(getuid());
	char name[128];
	snprintf(name, sizeof(name), "%s", pw && pw->pw_gecos && *pw->pw_gecos ? pw->pw_gecos : me());
	name[strcspn(name, ",")] = 0;
	if (!*name) snprintf(name, sizeof(name), "%s", me());
	text(c, S.font_title, name, x0 + 140, y + 64, x0 + cw - 20, t->bar_fg);
	char sub[160];
	snprintf(sub, sizeof(sub), "%s  Local account", me());
	text(c, S.font_small, sub, x0 + 140, y + 92, x0 + cw - 20, t->bar_fg2);
	y += 152;
	load_thumbs();
	int cols = (cw - 40 + 12) / (TH_W + 12);
	if (cols < 1) cols = 1;
	int rows = (S.nthumbs + cols - 1) / cols;
	int ch = 72 + rows * (TH_H + 12) + 52;
	card(c, x0, y, cw, ch);
	text(c, S.font_semi, "Adjust your photo", x0 + 20, y + 26, x0 + cw, t->bar_fg);
	text(c, S.font_small, "Shown here, on the lock screen and on the sign in screen. Pick one or browse.",
		x0 + 20, y + 46, x0 + cw, t->bar_fg2);
	for (int i = 0; i < S.nthumbs; i++) {
		int tx = x0 + 20 + (i % cols) * (TH_W + 12), ty = y + 64 + (i / cols) * (TH_H + 12);
		sel_frame(c, tx, ty, false, H_FACE + i);
		if (S.thumbs[i].px) draw_thumb(c, tx, ty, S.thumbs[i].px);
		else label_tile(c, tx, ty, "?", t->desktop);
		hit(tx, ty, TH_W, TH_H, H_FACE + i);
	}
	int by = y + 64 + rows * (TH_H + 12) + 4;
	button(c, x0 + 20, by, 150, "Browse photos", true, H_FACE_BROWSE);
	if (S.face) button(c, x0 + 182, by, 130, "Remove photo", false, H_FACE_DEL);
	if (S.msg[0] && S.pick_target != H_LOCK_BROWSE)
		text(c, S.font_small, S.msg, x0 + (S.face ? 328 : 186), by + 20, x0 + cw - 20, t->bar_fg2);
	return y + ch;
}

static int page_clip(struct canvas *c, int x0, int y, int cw) {
	const struct xde_theme *t = &S.theme;
	bool on = conf_int("clip_history", 1);
	int rows = on ? 4 : 1;
	card(c, x0, y, cw, 64 * rows);
	int ry = toggle_row(c, x0, y, cw, "Clipboard history", "Super+V shows what you copied, paste any item again", on, H_CL_HIST);
	if (on) {
		sep(c, x0, ry, cw);
		ry = toggle_row(c, x0, ry, cw, "Pictures", "Keep copied images too (PNG, up to 8192 px)", conf_int("clip_images", 1), H_CL_IMG);
		sep(c, x0, ry, cw);
		ry = toggle_row(c, x0, ry, cw, "Keep after restart", "Saved in ~/.local/share/xplora-de/clipboard",
			conf_int("clip_persist", 0), H_CL_PERSIST);
		sep(c, x0, ry, cw);
		char v[16];
		snprintf(v, sizeof(v), "%d", conf_int("clip_max", 25));
		ry = stepper(c, x0, ry, cw, "Items to keep", "Oldest ones go first, pinned ones stay", v, H_CL_MAX_M);
	}
	y = ry + 12;
	card(c, x0, y, cw, 64);
	text(c, S.font, "Clear clipboard data", x0 + 20, y + 26, x0 + cw - 160, t->bar_fg);
	text(c, S.font_small, "Everything except pinned items", x0 + 20, y + 44, x0 + cw - 160, t->bar_fg2);
	button(c, x0 + cw - 20 - 100, y + 16, 100, "Clear", false, H_CL_CLEAR);
	y += 76;
	text(c, S.font_small, "Passwords copied from password managers are never kept.", x0 + 4, y + 12, x0 + cw, t->bar_fg2);
	return y + 32;
}
static void bar_ctl(const char *cmd) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (!rt) return;
	char p[512];
	snprintf(p, sizeof(p), "%s/xde-bar.ctl", rt);
	int fd = open(p, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return;
	(void)!write(fd, cmd, strlen(cmd));
	close(fd);
}
static bool account_click(int id) {
	char v[16];
	if (id >= H_FACE && id < H_FACE + S.nthumbs) { S.pick_target = 0; face_set(S.thumbs[id - H_FACE].path); }
	else if (id == H_FACE_BROWSE || id == H_LOCK_BROWSE) pick_file(id);
	else if (id == H_FACE_DEL) face_remove();
	else if (id == H_LOCKW - 1) lock_set("");
	else if (id == H_LOCK_NONE) lock_set("none");
	else if (id >= H_LOCKW && id < H_LOCKW + S.nthumbs) lock_set(S.thumbs[id - H_LOCKW].path);
	else if (id == H_CL_HIST) themefile_conf_set(S.conf, "clip_history", conf_int("clip_history", 1) ? "0" : "1");
	else if (id == H_CL_IMG) themefile_conf_set(S.conf, "clip_images", conf_int("clip_images", 1) ? "0" : "1");
	else if (id == H_CL_PERSIST) themefile_conf_set(S.conf, "clip_persist", conf_int("clip_persist", 0) ? "0" : "1");
	else if (id == H_CL_MAX_M || id == H_CL_MAX_P) {
		int n = conf_int("clip_max", 25) + (id == H_CL_MAX_P ? 5 : -5);
		snprintf(v, sizeof(v), "%d", n < 5 ? 5 : n > 200 ? 200 : n);
		themefile_conf_set(S.conf, "clip_max", v);
	} else if (id == H_CL_CLEAR) bar_ctl("clipclear\n");
	else return false;
	return true;
}

static void click(int id) {
	if (id != -1 && (id < H_FIELD || id >= H_FIELD + NFIELDS)) S.field = -1;
	if (id >= H_NAV && id < H_NAV + NPAGES) { S.fb[F_SEARCH][0] = 0; set_page(id - H_NAV); redraw(); }
	else if (id >= H_FIELD && id < H_FIELD + NFIELDS) S.field = id - H_FIELD;
	else if (id >= H_ETH && id < H_ETH + 8) net_eth_toggle(id - H_ETH);
	else if (id == H_IP_EDIT) { int e = active_eth(); if (e >= 0) ip_open(net_eth(e)->path, false); }
	else if (id == H_IP6) S.ip6_off = !S.ip6_off;
	else if (net_click(id)) {}
	else if (id == H_IP_AUTO || id == H_IP_MAN) S.ip_manual = id == H_IP_MAN;
	else if (id == H_IP_SAVE) ip_save();
	else if (id == H_IP_CANCEL) { S.ip_edit = false; S.msg[0] = 0; }
	else if (id >= H_KB_DELAY_P && id <= H_KB_RATE_N) {
		char v[16];
		if (id <= H_KB_DELAY_N) {
			int d = kb_delay() + (id == H_KB_DELAY_N ? 50 : -50);
			snprintf(v, sizeof(v), "%d", d < 150 ? 150 : d > 2000 ? 2000 : d);
			themefile_conf_set(S.conf, "repeat_delay", v);
		} else {
			int r = kb_rate() + (id == H_KB_RATE_N ? 5 : -5);
			snprintf(v, sizeof(v), "%d", r < 0 ? 0 : r > 100 ? 100 : r);
			themefile_conf_set(S.conf, "repeat_rate", v);
		}
	} else if (id == H_KB_LAYOUT) {
		char lay[32], var[32];
		themefile_conf_get(S.conf, "kb_layout", lay, sizeof(lay), "");
		themefile_conf_get(S.conf, "kb_variant", var, sizeof(var), "");
		int cur = 0;
		for (int k = 0; k < NLAY; k++) if (!strcmp(lay, kb_lay[k]) && !strcmp(var, kb_var[k])) cur = k;
		cur = (cur + 1) % NLAY;
		themefile_conf_set(S.conf, "kb_layout", kb_lay[cur]);
		themefile_conf_set(S.conf, "kb_variant", kb_var[cur]);
	} else if (id >= H_SC_DEL && id < H_SC_DEL + 17) {
		char k[24];
		snprintf(k, sizeof(k), "shortcut%d", id - H_SC_DEL);
		themefile_conf_set(S.conf, k, "");
	} else if (id == H_SC_ADD) { S.sc_adding = true; S.field = F_SC_KEYS; S.msg[0] = 0; }
	else if (id == H_SC_SAVE) sc_save();
	else if (mouse_click(id)) {}
	else if (account_click(id)) {}
	else if (id == H_SC_CANCEL) { S.sc_adding = false; S.msg[0] = 0; }
	else if (id >= H_NAV && id < H_NAV + NPAGES) set_page(id - H_NAV);
	else if (id >= H_THEME && id < H_THEME + 3) {
		themefile_conf_set(S.conf, "theme", S.theme_names[id - H_THEME]);
		theme_publish();
		load_look(); /* the compositor and bar follow through their inotify watch */
	} else if (id >= H_WALL - 1 && id < H_WALL + MAXTHUMB) {
		const char *p = id == H_WALL - 1 ? "" : S.thumbs[id - H_WALL].path;
		themefile_conf_set(S.conf, "wallpaper", p);
		load_look();
		if (!S.lockw[0]) lock_publish();
	} else if (id >= H_HEAD && id < H_HEAD + S.nheads) {
		S.sel_head = id - H_HEAD;
		struct head *h = &S.heads[S.sel_head];
		S.moving_head = h->sel_enabled;
		S.orig_x = h->px; S.orig_y = h->py;
		S.drag_x = S.mx; S.drag_y = S.my;
	} else if (id == H_ROTATE && S.nheads) {
		struct head *h = &S.heads[S.sel_head];
		h->sel_transform = (h->sel_transform + 1) % 4;
	}
	else if ((id == H_MODE_PREV || id == H_MODE_NEXT) && S.nheads) step_size(&S.heads[S.sel_head], id == H_MODE_NEXT ? 1 : -1);
	else if ((id == H_HZ_PREV || id == H_HZ_NEXT) && S.nheads) step_hz(&S.heads[S.sel_head], id == H_HZ_NEXT ? 1 : -1);
	else if (id == H_MAIN && S.nheads) {
		themefile_conf_set(S.conf, "primary", S.heads[S.sel_head].name);
		snprintf(S.status, sizeof(S.status), "%s is now the main display", S.heads[S.sel_head].name);
		redraw();
		return;
	}
	else if (id >= H_TB_POS && id < H_TB_SCREENS + 10) taskbar_click(id);
	else if (id >= H_TB_HIDE && id <= H_TB_LOCK) taskbar_click2(id);
	else if (id >= H_PIN_UP && id < H_PIN_DEL + 30) pins_click(id); else if (id >= H_SCALE && id < H_SCALE + 5 && S.nheads) S.heads[S.sel_head].sel_scale = scales[id - H_SCALE];
	else if (id == H_ENABLE && S.nheads) S.heads[S.sel_head].sel_enabled ^= 1;
	else if (id >= H_ABOUT) about_click(id);
	else if (id >= H_PAGES) pages_click(id);
	else if (id == H_APPLY) display_apply();
	else if (id == H_IDENTIFY) identify_show();
	else if (id == H_BT_SWITCH) bt_set_powered(!bt_powered());
	else if (id >= H_BT_DEV && id < H_BT_DEV + 8) bt_activate(id - H_BT_DEV);
	else if (id == H_WIFI_SWITCH) net_set_wifi(!net_wifi_enabled());
	else if (id >= H_AP && id < H_AP + 8) {
		int i = id - H_AP;
		const struct net_ap *a = net_ap(i);
		if (a && a->active) net_disconnect(i);
		else if (S.pw_ap == i) S.pw_ap = -1;
		else if (!net_connect(i, NULL)) { S.pw_ap = i; explicit_bzero(S.pw, sizeof(S.pw)); }
	} else if (id == H_PW_GO) wifi_connect_typed();
	else if (id >= H_VPN && id < H_VPN + 8) net_vpn_toggle(id - H_VPN);
	else if (id == H_MUTE) audio_set_mute(!audio_muted());
	else if (id == H_SLIDER || id == H_MIC_SLIDER || (id >= H_APP_SL && id < H_APP_SL + 50)) { S.dragging = true; drag_id = id; slide(S.mx); }
	else if (id == H_MIC_MUTE) { int d = audio_default_of(AK_SOURCE); audio_set_mute_of(AK_SOURCE, d, !audio_mute_of(AK_SOURCE, d)); }
	else if (id >= H_SRC && id < H_SRC + 40) audio_set_default_of(AK_SOURCE, id - H_SRC);
	else if (id >= H_APP_MUTE && id < H_APP_MUTE + 50) audio_set_mute_of(AK_STREAM, id - H_APP_MUTE, !audio_mute_of(AK_STREAM, id - H_APP_MUTE));
	else if (id >= H_SINK && id < H_SINK + 32) audio_set_default(id - H_SINK);
	if ((id >= H_MODE_PREV && id <= H_ENABLE) || id == H_ROTATE || id == H_HZ_PREV || id == H_HZ_NEXT) {
		arrange_heads(-1);
		S.status[0] = 0;
	}
	redraw();
}

int ui_toggle_row(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub, bool on, int id) { return toggle_row(c, x0, y, cw, label, sub, on, id); }
int ui_stepper(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub, const char *val, int id) { return stepper(c, x0, y, cw, label, sub, val, id); }
int ui_choice_row(struct canvas *c, int x0, int y, int cw, const char *label, const char *sub,
		const char **opts, int n, int cur, int id0) { return choice_row(c, x0, y, cw, label, sub, opts, n, cur, id0); }
int ui_conf_int(const char *key, int def) { return conf_int(key, def); }

/* ---------- wayland plumbing ---------- */

static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *su, wl_fixed_t x, wl_fixed_t y) {
	S.mx = wl_fixed_to_double(x); S.my = wl_fixed_to_double(y);
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *su) {
	S.dragging = S.moving_head = false;
	if (S.hover != -1) { S.hover = -1; redraw(); }
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
	S.mx = wl_fixed_to_double(x); S.my = wl_fixed_to_double(y);
	if (S.dragging) { slide(S.mx); return; }
	if (S.moving_head && S.diagram_scale > 0) {
		struct head *h = &S.heads[S.sel_head];
		h->px = S.orig_x + lround((S.mx - S.drag_x) / S.diagram_scale);
		h->py = S.orig_y + lround((S.my - S.drag_y) / S.diagram_scale);
		redraw();
		return;
	}
	int h = hit_at(S.mx, S.my);
	if (h != S.hover) { S.hover = h; redraw(); }
}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
	if (st != WL_POINTER_BUTTON_STATE_PRESSED) {
		if (S.moving_head) {
			S.moving_head = false;
			if (fabs(S.mx - S.drag_x) + fabs(S.my - S.drag_y) >= 4) arrange_heads(S.sel_head);
			else { S.heads[S.sel_head].px = S.orig_x; S.heads[S.sel_head].py = S.orig_y; }
			redraw();
		}
		S.dragging = false;
		return;
	}
	int h = hit_at(S.mx, S.my);
	if (h >= 0) click(h);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
	if (a != WL_POINTER_AXIS_VERTICAL_SCROLL || S.mx < NAV_W) return;
	int max = S.content_h - S.h + 24;
	S.scroll += (int)(wl_fixed_to_double(v) * 3);
	if (S.scroll > max) S.scroll = max;
	if (S.scroll < 0) S.scroll = 0;
	S.hover = -1;
	redraw();
}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_src(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {}
static void p_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener ptr_l = {
	.enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button, .axis = p_axis,
	.frame = p_frame, .axis_source = p_src, .axis_stop = p_stop, .axis_discrete = p_disc,
};

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int fd, uint32_t size) {
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return;
	xkb_keymap_unref(S.km);
	xkb_state_unref(S.xks);
	S.km = xkb_keymap_new_from_string(S.xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	munmap(map, size);
	S.xks = S.km ? xkb_state_new(S.km) : NULL;
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su, struct wl_array *a) {}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su) {}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !S.xks) return;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(S.xks, key + 8);
	if (S.field >= 0) {
		char *fbuf = S.fb[S.field];
		if (sym == XKB_KEY_Escape) {
			if (S.field == F_SEARCH) fbuf[0] = 0;
			S.field = -1;
		} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) field_submit();
		else if (S.field == F_SEARCH && (sym == XKB_KEY_Down || sym == XKB_KEY_Up || sym == XKB_KEY_Tab)) {
			S.field = -1;
		} else if (sym == XKB_KEY_Tab) {
			int f = S.field + 1;
			if (S.field <= F_DNS) { if (f > F_DNS) f = S.ip_manual ? F_ADDR : F_DNS; if (!S.ip_manual) f = F_DNS; }
			else if (S.field <= F_SC_CMD) { if (f > F_SC_CMD) f = F_SC_KEYS; }
			else if (S.field <= F_HPSK) f = S.field == F_HSSID ? F_HPSK : F_HSSID;
			else f = S.field == F_HOT_SSID ? F_HOT_PSK : F_HOT_SSID;
			S.field = f;
		} else if (sym == XKB_KEY_BackSpace) {
			size_t n = strlen(fbuf);
			if (n) { do n--; while (n > 0 && ((unsigned char)fbuf[n] & 0xc0) == 0x80); fbuf[n] = 0; }
		} else {
			char u[8];
			int n = xkb_state_key_get_utf8(S.xks, key + 8, u, sizeof(u));
			size_t l = strlen(fbuf);
			if (n > 0 && (unsigned char)u[0] >= 0x20 && u[0] != 0x7f && l + n < 160) memcpy(fbuf + l, u, n + 1);
		}
		redraw();
		return;
	}
	if (S.pw_ap < 0) {
		/* Ctrl+W / Esc close; Ctrl+Tab style page keys */
		if (sym == XKB_KEY_Escape) S.closed = true;
		else if (sym == XKB_KEY_Down) nav_step(1);
		else if (sym == XKB_KEY_Up) nav_step(-1);
		else { /* just start typing to search */
			char u[8];
			int n = xkb_state_key_get_utf8(S.xks, key + 8, u, sizeof(u));
			if (n > 0 && (unsigned char)u[0] > 0x20 && u[0] != 0x7f) {
				S.field = F_SEARCH;
				memcpy(S.fb[F_SEARCH], u, n + 1);
				redraw();
			}
		}
		return;
	}
	if (sym == XKB_KEY_Escape) { S.pw_ap = -1; explicit_bzero(S.pw, sizeof(S.pw)); }
	else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { wifi_connect_typed(); return; }
	else if (sym == XKB_KEY_BackSpace) {
		size_t n = strlen(S.pw);
		if (n) { do n--; while (n > 0 && ((unsigned char)S.pw[n] & 0xc0) == 0x80); S.pw[n] = 0; }
	} else {
		char u[8];
		int n = xkb_state_key_get_utf8(S.xks, key + 8, u, sizeof(u));
		size_t l = strlen(S.pw);
		if (n > 0 && (unsigned char)u[0] >= 0x20 && u[0] != 0x7f && l + n < sizeof(S.pw)) memcpy(S.pw + l, u, n + 1);
		explicit_bzero(u, sizeof(u));
	}
	redraw();
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
	if (S.xks) xkb_state_update_mask(S.xks, dep, lat, lock, 0, 0, grp);
}
static void k_rep(void *d, struct wl_keyboard *k, int32_t r, int32_t de) {}
static const struct wl_keyboard_listener kbd_l = {
	.keymap = k_keymap, .enter = k_enter, .leave = k_leave, .key = k_key, .modifiers = k_mods, .repeat_info = k_rep,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !S.ptr) {
		S.ptr = wl_seat_get_pointer(s);
		wl_pointer_add_listener(S.ptr, &ptr_l, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !S.kbd) {
		S.kbd = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(S.kbd, &kbd_l, NULL);
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_l = { .capabilities = seat_caps, .name = seat_name };

static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t serial) { xdg_wm_base_pong(w, serial); }
static const struct xdg_wm_base_listener wm_l = { .ping = wm_ping };

static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
	xdg_surface_ack_configure(xs, serial);
	S.configured = true;
	redraw();
}
static const struct xdg_surface_listener xs_l = { .configure = xs_configure };
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) {
	if (w > 0) S.w = w < 720 ? 720 : w;
	if (h > 0) S.h = h < 480 ? 480 : h;
}
static void tl_close(void *d, struct xdg_toplevel *t) { S.closed = true; }
static void tl_bounds(void *d, struct xdg_toplevel *t, int32_t w, int32_t h) {}
static void tl_caps(void *d, struct xdg_toplevel *t, struct wl_array *c) {}
static const struct xdg_toplevel_listener tl_l = {
	.configure = tl_configure, .close = tl_close, .configure_bounds = tl_bounds, .wm_capabilities = tl_caps };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
	hidpi_global(r, name, iface);
	if (!strcmp(iface, wl_compositor_interface.name)) S.comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name)) S.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name)) {
		S.seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
		wl_seat_add_listener(S.seat, &seat_l, NULL);
	} else if (!strcmp(iface, xdg_wm_base_interface.name)) {
		S.wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(S.wm, &wm_l, NULL);
	} else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name))
		S.decomgr = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
	else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
		S.ls = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
	else if (!strcmp(iface, wl_output_interface.name) && ver >= 4 && S.nidf < MAXHEAD) {
		int i = S.nidf++;
		memset(&S.idf[i], 0, sizeof(S.idf[i]));
		S.idf[i].gname = name;
		S.idf[i].o = wl_registry_bind(r, name, &wl_output_interface, 4);
		wl_output_add_listener(S.idf[i].o, &out_l, (void *)(intptr_t)i);
	} else if (!strcmp(iface, zwlr_output_manager_v1_interface.name)) {
		S.outmgr = wl_registry_bind(r, name, &zwlr_output_manager_v1_interface, ver < 4 ? ver : 4);
		zwlr_output_manager_v1_add_listener(S.outmgr, &om_l, NULL);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {
	for (int i = 0; i < S.nidf; i++) {
		if (S.idf[i].gname != name) continue;
		identify_hide();
		wl_output_destroy(S.idf[i].o);
		/* keep indexes stable for listeners: move the last one in and re-point it */
		S.idf[i] = S.idf[--S.nidf];
		if (i < S.nidf) wl_proxy_set_user_data((struct wl_proxy *)S.idf[i].o, (void *)(intptr_t)i);
		return;
	}
}
static const struct wl_registry_listener reg_l = { .global = reg_global, .global_remove = reg_remove };

int main(int argc, char **argv) {
	S.datadir = getenv("XDE_DATA_DIR") ? getenv("XDE_DATA_DIR") : XDE_DATADIR;
	themefile_paths(S.confdir, sizeof(S.confdir), S.conf, sizeof(S.conf));
	snprintf(bar_conf, sizeof(bar_conf), "%s/bar.conf", S.confdir);
	mkdir(S.confdir, 0755);
	load_look();
	face_load();
	hotspot_defaults();
	lock_publish(); /* keeps the sign in screen in step with older configs */
	theme_publish();
	/* the three built in themes, for the preview cards */
	const char *names[3] = { "dark", "white", "void" };
	for (int i = 0; i < 3; i++) {
		snprintf(S.theme_names[i], sizeof(S.theme_names[i]), "%s", names[i]);
		themefile_load_name(&S.themes[i], S.datadir, names[i]);
	}
	bool want_identify = false;
	for (int i = 1; i < argc; i++) { /* xde-settings [display|bluetooth|network|personalization|sound|identify] */
		if (!strcmp(argv[i], "identify")) want_identify = true;
		for (int p = 0; p < NPAGES; p++) if (!strcmp(argv[i], page_keys[p])) S.page = p;
	}
	fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
	S.font = paint_font("pixelsize=14");
	S.font_small = paint_font("pixelsize=12");
	S.font_semi = paint_font("pixelsize=14:weight=semibold");
	S.font_title = paint_font("pixelsize=18");
	S.font_big = paint_font("pixelsize=36");
	S.font_mono = paint_font("mono:pixelsize=12");
	S.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

	S.dpy = wl_display_connect(NULL);
	if (!S.dpy) { fprintf(stderr, "xde-settings: no wayland display\n"); return 1; }
	struct wl_registry *reg = wl_display_get_registry(S.dpy);
	wl_registry_add_listener(reg, &reg_l, NULL);
	wl_display_roundtrip(S.dpy);
	if (!S.comp || !S.shm || !S.wm) { fprintf(stderr, "xde-settings: missing globals\n"); return 1; }
	wl_display_roundtrip(S.dpy); /* output heads */

	S.surf = wl_compositor_create_surface(S.comp);
	hidpi_add(S.surf, rescale, NULL);
	S.xs = xdg_wm_base_get_xdg_surface(S.wm, S.surf);
	xdg_surface_add_listener(S.xs, &xs_l, NULL);
	S.tl = xdg_surface_get_toplevel(S.xs);
	xdg_toplevel_add_listener(S.tl, &tl_l, NULL);
	xdg_toplevel_set_title(S.tl, "Settings");
	xdg_toplevel_set_app_id(S.tl, "xde-settings");
	xdg_toplevel_set_min_size(S.tl, 720, 560);
	if (S.decomgr) {
		struct zxdg_toplevel_decoration_v1 *dec = zxdg_decoration_manager_v1_get_toplevel_decoration(S.decomgr, S.tl);
		zxdg_toplevel_decoration_v1_set_mode(dec, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	}
	wl_surface_commit(S.surf);

	/* D-Bus + PipeWire, same modules (and same single thread) as the bar */
	bt_agent_enabled = false;
	net_init();
	bt_init(net_bus());
	audio_init();
	if (S.page == P_BT) bt_scan(true);

	/* watch xde.conf: theme changes made elsewhere repaint us too */
	int ifd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	inotify_add_watch(ifd, S.confdir, IN_CLOSE_WRITE | IN_MOVED_TO);
	S.idfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (want_identify) { wl_display_roundtrip(S.dpy); identify_show(); }
	struct pollfd fds[6];
	while (!S.closed) {
		while (wl_display_prepare_read(S.dpy) != 0) wl_display_dispatch_pending(S.dpy);
		wl_display_flush(S.dpy);
		fds[0] = (struct pollfd){ .fd = wl_display_get_fd(S.dpy), .events = POLLIN };
		fds[1] = (struct pollfd){ .fd = ifd, .events = POLLIN };
		net_pollfd(&fds[2]);
		audio_pollfd(&fds[3]);
		fds[4] = (struct pollfd){ .fd = S.idfd, .events = POLLIN };
		fds[5] = (struct pollfd){ .fd = -1 };
		if (S.ubus) {
			fds[5].fd = sd_bus_get_fd(S.ubus);
			fds[5].events = sd_bus_get_events(S.ubus);
		}
		if (poll(fds, 6, about_busy() ? 150 : -1) < 0) {
			wl_display_cancel_read(S.dpy);
			if (errno == EINTR) continue;
			break;
		}
		if (fds[0].revents & POLLIN) { if (wl_display_read_events(S.dpy) < 0) break; }
		else wl_display_cancel_read(S.dpy);
		if (fds[0].revents & (POLLERR | POLLHUP)) break;
		if (wl_display_dispatch_pending(S.dpy) < 0) break;
		if (fds[1].revents & POLLIN) {
			char ev[4096];
			while (read(ifd, ev, sizeof(ev)) > 0) {}
			load_look();
			redraw();
		}
		net_dispatch(&fds[2]);
		bt_after_dispatch();
		audio_dispatch(&fds[3]);
		if (fds[4].revents & POLLIN) { uint64_t n; (void)!read(S.idfd, &n, sizeof(n)); identify_hide(); }
		if (S.ubus) while (sd_bus_process(S.ubus, NULL) > 0) {}
		if (about_tick() && S.page == P_ABOUT) redraw();
	}
	if (S.page == P_BT) bt_scan(false);
	explicit_bzero(S.pw, sizeof(S.pw));
	wl_display_flush(S.dpy);
	return 0;
}
