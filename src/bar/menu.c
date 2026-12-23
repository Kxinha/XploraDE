/* Application menu for Xplora DE: a layer-shell surface owned by the xde-bar process,
 * laid out like KDE's launcher. User and search on top, categories on the left,
 * favorites (a grid) or the apps of the category on the right, power at the bottom.
 * Search goes over .desktop files (Desktop Entry Specification 1.5).
 * Nothing is kept while closed: the app list, surface and buffers are freed. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <malloc.h>
#include <math.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>
#include "shell.h"
#include "pins.h"
#include "clip.h"
#include "tray.h"
#include "../common/apps.h"

#define MW 680
#define MH 580
#define HEAD_H 60
#define FOOT_H 50
#define SIDE_W 196       /* categories */
#define CAT_H 34
#define COLS 5
#define ROWS 5
#define CELL_W ((MW - SIDE_W - 16) / COLS)
#define CELL_H 90
#define ROW_H 40
#define MAXRES 64
#define MAXPINNED 24

static struct {
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct buf bufs[2];
	bool open, configured, frame_pending, dirty;
	struct app *apps;
	int napps;
	int pinned[MAXPINNED], npinned, nexplicit; /* explicit pins first, then autofill */
	int res[MAXRES], nres;
	int *lst, nlst;      /* apps of the category on show */
	int cat, scroll;
	int ctx, ctx_x, ctx_y, ctx_hover; /* right click menu on app ctx (-1 closed) */
	char query[256];
	int sel, hover, press;
	double mx, my;
	struct fcft_font *f14, *f14b;
	/* keyboard */
	struct xkb_context *xkb;
	struct xkb_keymap *keymap;
	struct xkb_state *state;
	void (*pick)(const char *path, const char *name); /* pick mode: "New shortcut" */
} m = { .sel = -1, .hover = -1, .press = -1, .ctx = -1 };

/* freedesktop main categories folded the way KDE's launcher shows them */
static const char *cat_names[] = { "Favorites", "All Applications", "Development", "Education",
	"Games", "Graphics", "Internet", "Multimedia", "Office", "Settings", "System", "Utilities", "Other" };
static const char *cat_icons[] = { "emblem-favorite;bookmarks", "applications-all;applications-other", "applications-development",
	"applications-education;applications-science", "applications-games", "applications-graphics", "applications-internet",
	"applications-multimedia", "applications-office", "preferences-system;preferences-desktop", "applications-system",
	"applications-utilities", "applications-other" };
enum { CAT_FAV, CAT_ALL, CAT_FIRST, NCAT = 13 };
static int category_of(const char *cats) {
	static const struct { const char *key; int cat; } map[] = {
		{ "Settings", 9 }, { "Game", 4 }, { "Development", 2 }, { "Education", 3 }, { "Science", 3 },
		{ "Graphics", 5 }, { "Network", 6 }, { "AudioVideo", 7 }, { "Audio", 7 }, { "Video", 7 },
		{ "Office", 8 }, { "System", 10 }, { "Utility", 11 } };
	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (apps_list_any(cats, map[i].key)) return map[i].cat;
	return 12;
}

/* Pinned: "pinned = a.desktop;b.desktop" in xde.conf. Until the user pins or
 * unpins anything the defaults show, topped up alphabetically. */
static void build_pins(void) {
	char pins[4096];
	themefile_conf_get(b.conf, "pinned", pins, sizeof(pins), "\x01");
	bool custom = strcmp(pins, "\x01") != 0;
	if (!custom) snprintf(pins, sizeof(pins), "%s",
		"org.xplora.Xplora.desktop;xplora.desktop;foot.desktop;firefox.desktop;"
		"chromium.desktop;google-chrome.desktop;org.kde.konsole.desktop");
	m.npinned = 0;
	for (char *t = strtok(pins, ";"); t && m.npinned < MAXPINNED; t = strtok(NULL, ";")) {
		for (int i = 0; i < m.napps; i++) {
			if (!strcmp(m.apps[i].id, t)) { m.pinned[m.npinned++] = i; break; }
		}
	}
	/* until customized the whole shown grid counts as pinned, so the first
	 * unpin keeps everything else the user saw */
	m.nexplicit = m.npinned;
	for (int i = 0; !custom && i < m.napps && m.npinned < MAXPINNED; i++) {
		bool dup = false;
		for (int j = 0; j < m.npinned; j++) dup |= m.pinned[j] == i;
		if (!dup) m.pinned[m.npinned++] = i;
	}
	if (!custom) m.nexplicit = m.npinned;
}

static int pin_index(int app) {
	for (int j = 0; j < m.nexplicit; j++) if (m.pinned[j] == app) return j;
	return -1;
}

/* pin or unpin app (index into m.apps), saved to xde.conf */
static void toggle_pin(int app) {
	char list[4096] = "";
	size_t used = 0;
	int at = pin_index(app);
	for (int j = 0; j < m.nexplicit; j++) {
		if (j == at) continue;
		used += snprintf(list + used, sizeof(list) - used, "%s;", m.apps[m.pinned[j]].id);
		if (used >= sizeof(list)) return;
	}
	if (at < 0 && m.nexplicit >= MAXPINNED) return; /* grid full */
	if (at < 0) snprintf(list + used, sizeof(list) - used, "%s;", m.apps[app].id);
	themefile_conf_set(b.conf, "pinned", list);
	build_pins();
}

static void load_apps(void) {
	m.napps = apps_load(&m.apps);
	for (int i = 0; i < m.napps; i++) m.apps[i].cat = category_of(m.apps[i].cats ? m.apps[i].cats : "");
	build_pins();
}

static void free_apps(void) {
	apps_free(m.apps, m.napps);
	free(m.lst);
	m.apps = NULL;
	m.lst = NULL;
	m.napps = m.npinned = m.nres = m.nlst = m.nexplicit = 0;
}

/* ---------- search ---------- */

static int score(const struct app *a, const char *q) {
	char name[256];
	snprintf(name, sizeof(name), "%s", a->name);
	for (char *p = name; *p; p++) *p = tolower((unsigned char)*p);
	if (!strncmp(name, q, strlen(q))) return 0;            /* name prefix */
	const char *s = strstr(name, q);
	if (s && (s[-1] == ' ' || s[-1] == '-')) return 1;     /* word prefix */
	if (s) return 2;
	if (strstr(a->hay, q)) return 3;                       /* generic name, keywords, exec */
	return -1;
}

static void search(void) {
	char q[256];
	snprintf(q, sizeof(q), "%s", m.query);
	for (char *p = q; *p; p++) *p = tolower((unsigned char)*p);
	m.nres = 0;
	for (int pass = 0; pass <= 3 && m.nres < MAXRES; pass++) {
		for (int i = 0; i < m.napps && m.nres < MAXRES; i++) {
			if (score(&m.apps[i], q) == pass) m.res[m.nres++] = i;
		}
	}
	m.sel = m.nres ? 0 : -1;
	m.hover = -1;
	m.scroll = 0;
}

static void activate(struct app *a) {
	void (*pick)(const char *, const char *) = m.pick;
	m.pick = NULL;
	if (pick) { if (a->path) pick(a->path, a->name); }
	else app_launch(a, NULL);
	menu_close();
}

/* ---------- geometry ---------- */

enum { H_CAT = 2000, H_CTX = 3000, H_PWR = 4000, H_SET };

/* power menu; each one can be overridden by an env var (tests, other init systems) */
static const char *pwr_items[] = { "Lock", "Sleep", "Sign out", "Restart", "Shut down" };
#define NPWR 5
static int ctx_n(void);
static void power_run(int k) {
	static const char *envs[] = { "XDE_LOCK_CMD", "XDE_SUSPEND_CMD", "XDE_LOGOUT_CMD", "XDE_REBOOT_CMD", "XDE_POWEROFF_CMD" };
	char def[64];
	const char *pid = getenv("XDE_PID");
	const char *dflt[] = { getenv("XDE_LOCKER") && *getenv("XDE_LOCKER") ? getenv("XDE_LOCKER") : "xde-lock",
		"systemctl suspend", def, "systemctl reboot", "systemctl poweroff" };
	snprintf(def, sizeof(def), "kill -TERM %s", pid && *pid ? pid : "$PPID");
	const char *c = getenv(envs[k]);
	app_shell(c && *c ? c : dflt[k], false, NULL);
}
#define CTX_W 200
#define CTX_ROW 32
#define PWR_W 96
static int cats[NCAT], ncats;

static int grid_x(int i) { return SIDE_W + 8 + (i % COLS) * CELL_W; }
static int grid_y(int i) { return HEAD_H + 8 + (i / COLS) * CELL_H; }
/* Favorites is a grid, everything else a list */
static bool grid_view(void) { return !m.query[0] && m.cat == CAT_FAV; }

/* apps on show, in order */
static const int *rows(int *n) {
	if (m.query[0]) { *n = m.nres; return m.res; }
	*n = m.nlst;
	return m.lst;
}
static void list_box(int *x, int *y, int *w, int *h) {
	*x = m.query[0] ? 8 : SIDE_W + 8;
	*y = HEAD_H + 8;
	*w = MW - *x - 8;
	*h = MH - FOOT_H - 8 - *y;
}
static int visible_rows(void) { int x, y, w, h; list_box(&x, &y, &w, &h); return h / ROW_H; }

/* fill m.lst for the category, and the categories that have apps */
static void fill_list(void) {
	if (!m.lst) m.lst = malloc((m.napps + 1) * sizeof(int));
	m.nlst = 0;
	ncats = 0;
	cats[ncats++] = CAT_FAV;
	cats[ncats++] = CAT_ALL;
	for (int c = CAT_FIRST; c < NCAT; c++) {
		bool any = false;
		for (int i = 0; i < m.napps && !any; i++) any = m.apps[i].cat == c;
		if (any) cats[ncats++] = c;
	}
	if (m.cat == CAT_FAV) return; /* the grid reads m.pinned */
	for (int i = 0; i < m.napps; i++) if (m.cat == CAT_ALL || m.apps[i].cat == m.cat) m.lst[m.nlst++] = i;
}

static void clamp_scroll(void) {
	int n, max;
	rows(&n);
	max = n - visible_rows();
	if (m.scroll > max) m.scroll = max;
	if (m.scroll < 0) m.scroll = 0;
}

static int hit(double x, double y) {
	if (m.ctx >= 0) {
		int k = (int)(y - m.ctx_y - 4) / CTX_ROW;
		if (x >= m.ctx_x && x < m.ctx_x + CTX_W && y >= m.ctx_y + 4 && k >= 0 && k < ctx_n()) return H_CTX + k;
		return -1;
	}
	if (y >= MH - FOOT_H + 7 && y < MH - 7) {
		if (x >= MW - 8 - PWR_W && x < MW - 8) return H_PWR;
		if (x >= 8 && x < 8 + PWR_W) return H_SET;
		return -1;
	}
	if (!m.query[0] && x >= 8 && x < SIDE_W) {
		int i = (int)(y - HEAD_H - 8) / CAT_H;
		return y >= HEAD_H + 8 && i < ncats ? H_CAT + i : -1;
	}
	if (grid_view()) {
		for (int i = 0; i < m.npinned; i++) {
			int cx = grid_x(i), cy = grid_y(i);
			if (x >= cx && x < cx + CELL_W && y >= cy && y < cy + CELL_H) return i;
		}
		return -1;
	}
	int lx, ly, lw, lh, n;
	list_box(&lx, &ly, &lw, &lh);
	rows(&n);
	if (x < lx || x >= lx + lw || y < ly || y >= ly + visible_rows() * ROW_H) return -1;
	int i = m.scroll + (int)(y - ly) / ROW_H;
	return i < n ? i : -1;
}

static struct app *app_at(int i) {
	if (i < 0 || i >= H_CAT) return NULL;
	if (grid_view()) return i < m.npinned ? &m.apps[m.pinned[i]] : NULL;
	int n;
	const int *r = rows(&n);
	return i < n ? &m.apps[r[i]] : NULL;
}

/* ---------- drawing ---------- */

static void text_ellipsized(struct canvas *c, struct fcft_font *f, const char *s, int cx, int y,
		int maxw, uint32_t color, bool center) {
	char buf[256];
	snprintf(buf, sizeof(buf), "%s", s);
	int w = paint_text_width(f, buf);
	if (w > maxw) {
		size_t n = strlen(buf);
		while (n > 1) {
			n--;
			while (n > 0 && ((unsigned char)buf[n] & 0xc0) == 0x80) n--; /* utf-8 boundary */
			snprintf(buf + n, sizeof(buf) - n, "…");
			if ((w = paint_text_width(f, buf)) <= maxw) break;
		}
	}
	int x = center ? cx - w / 2 : cx;
	paint_text(c, f, buf, x, y, c->w, color);
}

static void draw_magnifier(struct canvas *c, float x, float y, uint32_t color) {
	const float r = 5.5f;
	for (int k = 0; k < 24; k++) {
		float a0 = k * 6.2831853f / 24, a1 = (k + 1) * 6.2831853f / 24;
		paint_line(c, x + r * cosf(a0), y + r * sinf(a0), x + r * cosf(a1), y + r * sinf(a1),
			1.2f, color);
	}
	paint_line(c, x + r * 0.72f, y + r * 0.72f, x + r * 1.75f, y + r * 1.75f, 1.4f, color);
}

static void mframe_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener mframe_listener = { .done = mframe_done };

static void draw(void);
static void rescale(void *d) { draw(); }
static void draw(void) {
	if (!m.open || !m.configured) return;
	if (m.frame_pending) { m.dirty = true; return; }
	struct canvas c;
	struct buf *x = surf_buf(m.surf, m.bufs, MW, MH, &c);
	if (!x) { m.dirty = true; return; }
	const struct xde_theme *t = &b.theme;
	memset(x->px, 0, x->size);
	look_panel(&c, 0, 0, MW, MH, t);
	int asc = m.f14 ? m.f14->ascent : 12;

	/* the apps sit on the view color, the rest of the panel frames them */
	int px = m.query[0] ? 1 : SIDE_W, ph = MH - HEAD_H - FOOT_H;
	uint32_t line = premul(t->menu_field_border, 1);
	paint_fill(&c, px, HEAD_H, MW - 1 - px, ph, premul(t->menu_field, 1));
	paint_fill(&c, 1, HEAD_H, MW - 2, 1, line);
	paint_fill(&c, 1, HEAD_H + ph - 1, MW - 2, 1, line);
	if (!m.query[0]) paint_fill(&c, SIDE_W, HEAD_H, 1, ph, line);

	/* header: who is using it, then the search field */
	struct passwd *pw = getpwuid(getuid());
	char uname[64];
	snprintf(uname, sizeof(uname), "%s", pw && pw->pw_gecos && pw->pw_gecos[0] && pw->pw_gecos[0] != ',' ?
		pw->pw_gecos : pw ? pw->pw_name : "?");
	uname[strcspn(uname, ",")] = 0;
	int hy = HEAD_H / 2;
	paint_dot(&c, 30, hy, 16, t->accent);
	char ini[2] = { (char)toupper((unsigned char)uname[0]), 0 };
	paint_text(&c, m.f14b, ini, 30 - paint_text_width(m.f14b, ini) / 2, hy + (m.f14b ? m.f14b->ascent : 12) / 2 - 1, MW, look_on_accent(t));
	text_ellipsized(&c, m.f14, uname, 56, hy + asc / 2 - 1, SIDE_W - 64, t->bar_fg, false);

	int fx = SIDE_W, fy = 13, fw = MW - SIDE_W - 14, fh = 34, base = hy + asc / 2 - 1;
	look_field(&c, fx, fy, fw, fh, t, true);
	draw_magnifier(&c, fx + 17, hy - 1, t->bar_fg2);
	if (m.query[0]) {
		int tw = paint_text(&c, m.f14, m.query, fx + 34, base, fx + fw - 12, t->bar_fg);
		paint_fill(&c, fx + 35 + tw, fy + 9, 1, fh - 18, premul(t->bar_fg, 1));
	} else {
		paint_fill(&c, fx + 34, fy + 9, 1, fh - 18, premul(t->bar_fg, 1));
		paint_text(&c, m.f14, m.pick ? "New shortcut: pick an app or search" : "Search", fx + 38, base, fx + fw - 12, t->bar_fg2);
	}

	for (int i = 0; !m.query[0] && i < ncats; i++) {
		int ry = HEAD_H + 8 + i * CAT_H;
		if (cats[i] == m.cat) look_sel(&c, 8, ry, SIDE_W - 16, CAT_H - 2, t);
		else if (m.hover == H_CAT + i) look_hover(&c, 8, ry, SIDE_W - 16, CAT_H - 2, t);
		icon_draw_any(&c, 16, ry + (CAT_H - 2 - 22) / 2, 22, cat_icons[cats[i]]);
		paint_text(&c, m.f14, cat_names[cats[i]], 46, ry + CAT_H / 2 + asc / 2 - 2, SIDE_W - 12, t->bar_fg);
	}

	if (grid_view()) {
		for (int i = 0; i < m.npinned; i++) {
			struct app *a = &m.apps[m.pinned[i]];
			int cx = grid_x(i), cy = grid_y(i);
			if (i == m.sel || (i == m.press && i == m.hover)) look_sel(&c, cx + 2, cy + 2, CELL_W - 4, CELL_H - 4, t);
			else if (i == m.hover || i == m.ctx) look_hover(&c, cx + 2, cy + 2, CELL_W - 4, CELL_H - 4, t);
			draw_app_icon(&c, cx + (CELL_W - 40) / 2, cy + 12, 40, a->name, a->icon);
			text_ellipsized(&c, b.font, a->name, cx + CELL_W / 2, cy + 73, CELL_W - 10, t->bar_fg, true);
		}
		if (!m.npinned) text_ellipsized(&c, m.f14, "Right click an app to add it to Favorites", (SIDE_W + MW) / 2, HEAD_H + 60, MW - SIDE_W - 40, t->bar_fg2, true);
	} else {
		int lx, ly, lw, lh, n;
		list_box(&lx, &ly, &lw, &lh);
		const int *r = rows(&n);
		int vis = visible_rows();
		for (int k = 0; k < vis && m.scroll + k < n; k++) {
			int i = m.scroll + k;
			struct app *a = &m.apps[r[i]];
			int ry = ly + k * ROW_H;
			if (i == m.sel || (i == m.press && i == m.hover)) look_sel(&c, lx, ry, lw - 8, ROW_H - 2, t);
			else if (i == m.hover || i == m.ctx) look_hover(&c, lx, ry, lw - 8, ROW_H - 2, t);
			draw_app_icon(&c, lx + 10, ry + 5, 28, a->name, a->icon);
			text_ellipsized(&c, m.f14, a->name, lx + 50, ry + ROW_H / 2 + asc / 2 - 2, lw - 70, t->bar_fg, false);
		}
		if (n > vis) { /* scroll thumb */
			int th = lh * vis / n, ty = ly + (lh - th) * m.scroll / (n - vis);
			paint_rrect(&c, lx + lw - 4, ty, 4, th, 2, t->indicator);
		}
		if (m.query[0] && !m.nres) {
			char msg[300];
			snprintf(msg, sizeof(msg), "No results for \"%s\"", m.query);
			text_ellipsized(&c, m.f14, msg, MW / 2, HEAD_H + 60, MW - 64, t->bar_fg2, true);
		}
	}

	/* footer: Settings on the left, how to leave on the right */
	int fty = MH - FOOT_H + 7, fbh = FOOT_H - 14, fcy = fty + fbh / 2;
	for (int k = 0; k < 2; k++) {
		int bx = k ? MW - 8 - PWR_W : 8, id = k ? H_PWR : H_SET;
		if (k && m.ctx == H_PWR) look_sel(&c, bx, fty, PWR_W, fbh, t);
		else if (m.hover == id) look_hover(&c, bx, fty, PWR_W, fbh, t);
		float cx = bx + 20, cy = fcy, rr = 6.5f;
		if (k) { /* open ring with a bar */
			for (int s = 0; s < 14; s++) {
				float a0 = (float)(-M_PI / 2 + 0.6 + s * (2 * M_PI - 1.2) / 14);
				float a1 = (float)(-M_PI / 2 + 0.6 + (s + 1) * (2 * M_PI - 1.2) / 14);
				paint_line(&c, cx + rr * cosf(a0), cy + rr * sinf(a0), cx + rr * cosf(a1), cy + rr * sinf(a1), 1.4f, t->bar_fg);
			}
			paint_line(&c, cx, cy - 9, cx, cy - 1, 1.4f, t->bar_fg);
		} else { /* three sliders */
			for (int s = 0; s < 3; s++) {
				float sy = cy - 5 + s * 5, kx = cx + (s == 1 ? 3 : -3);
				paint_line(&c, cx - 7, sy, cx + 7, sy, 1.3f, t->bar_fg);
				paint_dot(&c, kx, sy, 2.3f, t->bar_fg);
			}
		}
		paint_text(&c, b.font, k ? "Leave" : "Settings", bx + 35, fcy + (b.font ? b.font->ascent : 11) / 2 - 1, bx + PWR_W, t->bar_fg);
	}

	struct app *ca = m.ctx >= 0 ? app_at(m.ctx) : NULL;
	if (ca || m.ctx == H_PWR) {
		const char *items[] = { "Open", ca && pin_index((int)(ca - m.apps)) >= 0 ? "Remove from Favorites" : "Add to Favorites",
			"Add to Desktop", ca && pins_has(ca->id) ? "Unpin from taskbar" : "Pin to taskbar" };
		look_panel(&c, m.ctx_x, m.ctx_y, CTX_W, ctx_n() * CTX_ROW + 8, t);
		for (int k = 0; k < ctx_n(); k++) {
			int ry = m.ctx_y + 4 + k * CTX_ROW;
			if (m.hover == H_CTX + k) look_sel(&c, m.ctx_x + 4, ry, CTX_W - 8, CTX_ROW, t);
			paint_text(&c, m.f14, ca ? items[k] : pwr_items[k], m.ctx_x + 16, ry + CTX_ROW / 2 + asc / 2 - 1,
				m.ctx_x + CTX_W - 8, t->bar_fg);
		}
	}
	hidpi_attach(m.surf, x->wl, MW, MH);
	struct wl_callback *cb = wl_surface_frame(m.surf);
	wl_callback_add_listener(cb, &mframe_listener, NULL);
	m.frame_pending = true;
	wl_surface_commit(m.surf);
	x->busy = true;
	m.dirty = false;
}

static void mframe_done(void *data, struct wl_callback *cb, uint32_t t) {
	wl_callback_destroy(cb);
	m.frame_pending = false;
	if (m.dirty) draw();
}

void menu_redraw(void) { draw(); }

/* ---------- open / close ---------- */

static void mls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial,
		uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(s, serial);
	m.configured = true;
	draw();
}
static void mls_closed(void *d, struct zwlr_layer_surface_v1 *s) { menu_close(); }
static const struct zwlr_layer_surface_v1_listener mls_listener = {
	.configure = mls_configure, .closed = mls_closed,
};

bool menu_is_open(void) { return m.open; }
bool menu_owns(struct wl_surface *s) { return m.open && s && s == m.surf; }

static void menu_open(void) {
	if (!m.f14) {
		m.f14 = paint_font("pixelsize=14");
		m.f14b = paint_font("pixelsize=14:weight=semibold");
	}
	load_apps();
	m.query[0] = 0;
	m.sel = m.hover = m.press = m.ctx = -1;
	m.cat = CAT_FAV;
	m.scroll = 0;
	fill_list();
	m.surf = wl_compositor_create_surface(b.comp);
	hidpi_add(m.surf, rescale, NULL);
	m.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, m.surf, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-start");
	zwlr_layer_surface_v1_add_listener(m.ls, &mls_listener, NULL);
	zwlr_layer_surface_v1_set_size(m.ls, MW, MH);
	popup_anchor(m.ls, false);
	zwlr_layer_surface_v1_set_keyboard_interactivity(m.ls,
		ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	wl_surface_commit(m.surf);
	m.open = true;
	m.configured = m.frame_pending = m.dirty = false;
	draw_bar(); /* its button shows the menu is open */
}

void menu_close(void) {
	m.pick = NULL;
	if (!m.open) return;
	if (b.ptr_surf == m.surf) b.ptr_surf = NULL;
	zwlr_layer_surface_v1_destroy(m.ls);
	hidpi_del(m.surf);
	wl_surface_destroy(m.surf);
	m.ls = NULL;
	m.surf = NULL;
	shm_bufs_free(m.bufs);
	m.bufs[0].busy = m.bufs[1].busy = false;
	free_apps();
	m.open = false;
	/* give back what the scan touched */
	malloc_trim(0);
	draw_bar();
}

void menu_toggle(void) {
	m.pick = NULL;
	if (m.open) menu_close();
	else menu_open();
}

void menu_pick(void (*cb)(const char *desktop_path, const char *name)) {
	if (m.open) menu_close();
	menu_open();
	m.pick = cb;
}

/* ---------- pointer ---------- */

void menu_motion(double x, double y) {
	m.mx = x; m.my = y;
	int h = hit(x, y);
	if (h >= H_CAT && h < H_CTX && cats[h - H_CAT] != m.cat) {
		m.cat = cats[h - H_CAT];
		m.scroll = 0; m.sel = -1;
		fill_list();
		m.hover = h;
		draw();
		return;
	}
	if (h != m.hover) { m.hover = h; draw(); }
}
void menu_leave(void) {
	m.press = -1;
	if (m.hover != -1) { m.hover = -1; draw(); }
}
void menu_scroll(double delta) {
	if (m.ctx >= 0 || grid_view()) return;
	m.scroll += delta > 0 ? 3 : -3;
	clamp_scroll();
	m.hover = hit(m.mx, m.my);
	draw();
}

static int ctx_n(void) { return m.ctx == H_PWR ? NPWR : 4; }

static void ctx_run(int k) {
	if (m.ctx == H_PWR) {
		m.ctx = -1;
		menu_close();
		power_run(k);
		return;
	}
	struct app *a = app_at(m.ctx);
	m.ctx = -1;
	if (!a) { draw(); return; }
	if (k == 0) { activate(a); return; }
	if (k == 1) {
		toggle_pin((int)(a - m.apps));
		clamp_scroll();
	}
	if (k == 2 && a->path) desktop_add_shortcut(a->path);
	if (k == 3) pins_toggle(a->id);
	m.hover = hit(m.mx, m.my);
	draw();
}

void menu_button(uint32_t button, bool pressed) {
	int h = hit(m.mx, m.my);
	if (m.ctx >= 0) { /* the popup eats the click; outside it just closes */
		if (pressed) return;
		if (h >= H_CTX && button == BTN_LEFT) ctx_run(h - H_CTX);
		else { m.ctx = -1; m.hover = hit(m.mx, m.my); draw(); }
		return;
	}
	if (button == BTN_RIGHT) {
		if (pressed || !app_at(h) || m.pick) return;
		m.ctx = h;
		m.ctx_x = (int)m.mx + CTX_W > MW - 8 ? MW - 8 - CTX_W : (int)m.mx;
		m.ctx_y = (int)m.my + 4 * CTX_ROW + 8 > MH - 8 ? MH - 8 - 4 * CTX_ROW - 8 : (int)m.my;
		m.hover = hit(m.mx, m.my);
		draw();
		return;
	}
	if (button != BTN_LEFT) return;
	if (pressed) {
		m.press = h;
		draw();
		return;
	}
	bool same = h == m.press;
	m.press = -1;
	if (same && h == H_PWR) {
		m.ctx = H_PWR;
		m.ctx_x = MW - 8 - CTX_W;
		m.ctx_y = MH - FOOT_H - NPWR * CTX_ROW - 8;
		m.hover = hit(m.mx, m.my);
		draw();
		return;
	}
	if (same && h == H_SET) {
		menu_close();
		app_shell("xde-settings", false, NULL);
		return;
	}
	if (same && h >= H_CAT && h < H_CTX) {
		m.cat = cats[h - H_CAT];
		m.scroll = 0; m.sel = -1;
		fill_list();
		draw();
		return;
	}
	struct app *a = same ? app_at(h) : NULL;
	if (a) activate(a);
	else draw();
}

/* ---------- keyboard ---------- */

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t size) {
	if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return;
	if (!m.xkb) m.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_keymap *km = xkb_keymap_new_from_string(m.xkb, map,
		XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	munmap(map, size);
	if (!km) return;
	xkb_state_unref(m.state);
	xkb_keymap_unref(m.keymap);
	m.keymap = km;
	m.state = xkb_state_new(km);
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s,
		struct wl_array *keys) {
	b.kb_surf = s;
	desktop_kb_enter(s);
}
bool kb_ctrl(void) { return m.state && xkb_state_mod_name_is_active(m.state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0; }
bool kb_shift(void) { return m.state && xkb_state_mod_name_is_active(m.state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0; }
static void k_leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {
	if (b.kb_surf == s) b.kb_surf = NULL;
	desktop_kb_leave(s);
	/* popups close when something else takes focus */
	if (menu_owns(s)) menu_close();
	if (qs_owns(s)) qs_close();
	if (tray_owns(s)) tray_menu_close();
	if (panel_owns(s)) panel_close();
	if (taskmenu_owns(s)) taskmenu_close();
	if (clip_owns(s)) clip_close();
}

static void move_sel(int dx, int dy) {
	if (grid_view()) {
		if (m.sel >= 0 || dy) {
			int s = m.sel < 0 ? 0 : m.sel + dx + dy * COLS;
			if (dx < 0 && m.sel % COLS == 0) m.sel = -1; /* back to the categories */
			else if (s >= 0 && s < m.npinned) m.sel = s;
			return;
		}
	}
	if (!m.query[0] && dx) { /* Left/Right walk the categories */
		int i = 0;
		while (i < ncats && cats[i] != m.cat) i++;
		i += dx;
		if (i >= 0 && i < ncats) { m.cat = cats[i]; m.scroll = 0; m.sel = -1; fill_list(); }
		return;
	}
	int n;
	rows(&n);
	if (!n) return;
	int s = m.sel + dy + (m.query[0] ? dx : 0);
	m.sel = s < 0 ? 0 : s >= n ? n - 1 : s;
	if (m.sel < m.scroll) m.scroll = m.sel;
	if (m.sel >= m.scroll + visible_rows()) m.scroll = m.sel - visible_rows() + 1;
}

static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key,
		uint32_t state) {
	if (!m.state || state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(m.state, key + 8);
	if (clip_open() && clip_key(sym)) return;
	if (b.kb_surf && desktop_kb_owns(b.kb_surf)) {
		char du[16] = "";
		xkb_state_key_get_utf8(m.state, key + 8, du, sizeof(du));
		desktop_key(sym, du, kb_ctrl());
		return;
	}
	if (qs_is_open()) {
		/* the Wi-Fi password box gets the keys while it is open */
		char qu[16] = "";
		if (sym != XKB_KEY_Escape) xkb_state_key_get_utf8(m.state, key + 8, qu, sizeof(qu));
		if (qs_key(sym, qu)) return;
		if (sym == XKB_KEY_Escape) { qs_close(); return; }
	}
	if (panel_current() && sym == XKB_KEY_Escape) { panel_close(); return; }
	if (tray_menu_open() && sym == XKB_KEY_Escape) { tray_menu_close(); return; }
	if (taskmenu_open() && sym == XKB_KEY_Escape) { taskmenu_close(); return; }
	if (!m.open) return;
	switch (sym) {
	case XKB_KEY_Escape:
		if (m.ctx >= 0) { m.ctx = -1; draw(); }
		else if (m.query[0]) { m.query[0] = 0; m.sel = -1; m.hover = -1; m.scroll = 0; draw(); }
		else menu_close();
		return;
	case XKB_KEY_Return: case XKB_KEY_KP_Enter: {
		struct app *a = app_at(m.sel);
		if (a) activate(a);
		return;
	}
	case XKB_KEY_Up: move_sel(0, -1); draw(); return;
	case XKB_KEY_Down: move_sel(0, 1); draw(); return;
	case XKB_KEY_Left: if (!m.query[0]) { move_sel(-1, 0); draw(); } return;
	case XKB_KEY_Right: if (!m.query[0]) { move_sel(1, 0); draw(); } return;
	case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab:
		if (!m.query[0]) { m.sel = -1; move_sel(sym == XKB_KEY_Tab ? 1 : -1, 0); draw(); }
		return;
	case XKB_KEY_Page_Up: case XKB_KEY_Page_Down:
		move_sel(0, (sym == XKB_KEY_Page_Up ? -1 : 1) * visible_rows()); draw(); return;
	case XKB_KEY_BackSpace: {
		size_t n = strlen(m.query);
		if (!n) return;
		do n--; while (n > 0 && ((unsigned char)m.query[n] & 0xc0) == 0x80);
		m.query[n] = 0;
		if (m.query[0]) search(); else { m.sel = -1; m.scroll = 0; }
		draw();
		return;
	}
	}
	char utf[16];
	int n = xkb_state_key_get_utf8(m.state, key + 8, utf, sizeof(utf));
	if (n <= 0 || (unsigned char)utf[0] < 0x20 || utf[0] == 0x7f) return;
	size_t ql = strlen(m.query);
	if (ql + n >= sizeof(m.query)) return;
	memcpy(m.query + ql, utf, n + 1);
	search();
	draw();
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t dep,
		uint32_t lat, uint32_t lock, uint32_t group) {
	if (m.state) xkb_state_update_mask(m.state, dep, lat, lock, 0, 0, group);
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {}

const struct wl_keyboard_listener menu_kbd_listener = {
	.keymap = k_keymap, .enter = k_enter, .leave = k_leave, .key = k_key,
	.modifiers = k_mods, .repeat_info = k_repeat,
};
