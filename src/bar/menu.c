/* Start menu for Xplora DE: a layer-shell surface owned by the xde-bar process.
 * Pinned grid + search over .desktop files (Desktop Entry Specification 1.5).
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
#include "tray.h"

#define MW 640
#define MH 600
#define PAD 32
#define COLS 6
#define ROWS 4
#define CELL_H 84
#define ROW_H 44
#define MAXRES 10
#define FOOT_H 64

struct app {
	char *id, *name, *exec, *icon, *hay; /* hay = lowercase name + generic + keywords + exec */
	char *path;
	bool terminal;
};

static struct {
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct buf bufs[2];
	bool open, configured, frame_pending, dirty;
	struct app *apps;
	int napps;
	int pinned[COLS * ROWS], npinned;
	int res[MAXRES], nres;
	char query[256];
	int sel, hover, press;
	double mx, my;
	struct fcft_font *f14, *f14b;
	/* keyboard */
	struct xkb_context *xkb;
	struct xkb_keymap *keymap;
	struct xkb_state *state;
	void (*pick)(const char *path, const char *name); /* pick mode: "New shortcut" */
} m = { .sel = -1, .hover = -1, .press = -1 };

/* ---------- .desktop parsing ---------- */

static char *dupval(const char *v) {
	/* Unescape \s \n \t \r \\ per the spec's string escapes. */
	char *o = malloc(strlen(v) + 1), *p = o;
	for (; *v; v++) {
		if (*v == '\\' && v[1]) {
			v++;
			*p++ = *v == 's' ? ' ' : *v == 'n' ? '\n' : *v == 't' ? '\t' : *v == 'r' ? '\r' : *v;
		} else {
			*p++ = *v;
		}
	}
	*p = 0;
	return o;
}

static bool list_has(const char *list, const char *item) {
	size_t n = strlen(item);
	for (const char *p = list; *p;) {
		const char *e = strchr(p, ';');
		size_t l = e ? (size_t)(e - p) : strlen(p);
		if (l == n && !strncasecmp(p, item, n)) return true;
		if (!e) break;
		p = e + 1;
	}
	return false;
}

static void locale_keys(char *full, size_t fl, char *lang, size_t ll) {
	const char *l = getenv("LC_ALL");
	if (!l || !*l) l = getenv("LC_MESSAGES");
	if (!l || !*l) l = getenv("LANG");
	if (!l) l = "";
	snprintf(full, fl, "%s", l);
	full[strcspn(full, ".@")] = 0; /* pt_BR.UTF-8 -> pt_BR */
	snprintf(lang, ll, "%s", full);
	lang[strcspn(lang, "_")] = 0;  /* pt */
}

static bool app_seen(const char *id) {
	for (int i = 0; i < m.napps; i++) if (!strcmp(m.apps[i].id, id)) return true;
	return false;
}

static bool on_path(const char *prog) {
	if (strchr(prog, '/')) return access(prog, X_OK) == 0;
	const char *path = getenv("PATH");
	if (!path) path = "/usr/local/bin:/usr/bin";
	char buf[1024];
	for (const char *p = path; *p;) {
		const char *e = strchr(p, ':');
		int l = e ? (int)(e - p) : (int)strlen(p);
		snprintf(buf, sizeof(buf), "%.*s/%s", l, p, prog);
		if (access(buf, X_OK) == 0) return true;
		if (!e) break;
		p = e + 1;
	}
	return false;
}

static void parse_desktop(const char *path, const char *id) {
	if (app_seen(id)) return; /* earlier dirs win (XDG_DATA_HOME first) */
	FILE *f = fopen(path, "r");
	if (!f) return;
	char full[32], lang[16];
	locale_keys(full, sizeof(full), lang, sizeof(lang));
	char kfull[48], klang[48];
	snprintf(kfull, sizeof(kfull), "Name[%s]", full);
	snprintf(klang, sizeof(klang), "Name[%s]", lang);
	char *name = NULL, *lname = NULL, *fname = NULL, *gen = NULL, *kw = NULL, *exec = NULL,
		*icon = NULL, *type = NULL;
	bool hidden = false, terminal = false, in_group = false;
	const char *desk = getenv("XDG_CURRENT_DESKTOP");
	if (!desk) desk = "XploraDE";
	char line[4096];
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') {
			if (in_group) break; /* only the [Desktop Entry] group matters */
			in_group = !strcmp(line, "[Desktop Entry]");
			continue;
		}
		if (!in_group || line[0] == '#') continue;
		char *eq = strchr(line, '=');
		if (!eq) continue;
		char *k = line, *v = eq + 1;
		char *ke = eq;
		while (ke > k && ke[-1] == ' ') ke--;
		*ke = 0;
		while (*v == ' ') v++;
		if (!strcmp(k, "Name") && !name) name = dupval(v);
		else if (!strcmp(k, kfull) && !fname) fname = dupval(v);
		else if (!strcmp(k, klang) && !lname) lname = dupval(v);
		else if (!strcmp(k, "GenericName") && !gen) gen = dupval(v);
		else if (!strcmp(k, "Keywords") && !kw) kw = dupval(v);
		else if (!strcmp(k, "Exec") && !exec) exec = dupval(v);
		else if (!strcmp(k, "Icon") && !icon) icon = dupval(v);
		else if (!strcmp(k, "Type") && !type) type = dupval(v);
		else if (!strcmp(k, "NoDisplay") || !strcmp(k, "Hidden")) hidden |= !strcmp(v, "true");
		else if (!strcmp(k, "Terminal")) terminal = !strcmp(v, "true");
		else if (!strcmp(k, "OnlyShowIn")) hidden |= !list_has(v, desk);
		else if (!strcmp(k, "NotShowIn")) hidden |= list_has(v, desk);
		else if (!strcmp(k, "TryExec")) hidden |= !on_path(v);
	}
	fclose(f);
	char *show = fname ? fname : lname ? lname : name;
	bool ok = !hidden && show && exec && type && !strcmp(type, "Application");
	if (ok) {
		if (m.napps % 64 == 0) m.apps = realloc(m.apps, (m.napps + 64) * sizeof(struct app));
		struct app *a = &m.apps[m.napps++];
		a->id = strdup(id);
		a->path = strdup(path);
		a->name = strdup(show);
		a->exec = exec; exec = NULL;
		a->icon = icon; icon = NULL;
		a->terminal = terminal;
		size_t hl = strlen(show) + (name ? strlen(name) : 0) + (gen ? strlen(gen) : 0) +
			(kw ? strlen(kw) : 0) + strlen(a->exec) + 8;
		a->hay = malloc(hl);
		snprintf(a->hay, hl, "%s\n%s\n%s\n%s\n%s", show, name ? name : "", gen ? gen : "",
			kw ? kw : "", a->exec);
		for (char *p = a->hay; *p; p++) *p = tolower((unsigned char)*p);
	} else {
		/* A hidden entry still shadows the same id in later dirs. */
		if (m.napps % 64 == 0) m.apps = realloc(m.apps, (m.napps + 64) * sizeof(struct app));
		m.apps[m.napps++] = (struct app){ .id = strdup(id) };
	}
	free(name); free(lname); free(fname); free(gen); free(kw); free(exec); free(icon); free(type);
}

static void scan_dir(const char *dir, const char *prefix) {
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (e->d_name[0] == '.') continue;
		char path[1024], id[512];
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		struct stat st;
		if (stat(path, &st) < 0) continue;
		if (S_ISDIR(st.st_mode)) {
			/* subdirs become id prefixes: kde/foo.desktop -> kde-foo.desktop */
			snprintf(id, sizeof(id), "%s%s-", prefix, e->d_name);
			scan_dir(path, id);
		} else {
			size_t n = strlen(e->d_name);
			if (n > 8 && !strcmp(e->d_name + n - 8, ".desktop")) {
				snprintf(id, sizeof(id), "%s%s", prefix, e->d_name);
				parse_desktop(path, id);
			}
		}
	}
	closedir(d);
}

static int by_name(const void *a, const void *c) {
	const struct app *x = a, *y = c;
	if (!x->name || !y->name) return !x->name - !y->name;
	return strcasecmp(x->name, y->name);
}

static void load_apps(void) {
	char dir[1024];
	const char *home = getenv("HOME");
	const char *dh = getenv("XDG_DATA_HOME");
	if (dh && *dh) snprintf(dir, sizeof(dir), "%s/applications", dh);
	else snprintf(dir, sizeof(dir), "%s/.local/share/applications", home ? home : "/");
	scan_dir(dir, "");
	const char *dd = getenv("XDG_DATA_DIRS");
	if (!dd || !*dd) dd = "/usr/local/share:/usr/share";
	for (const char *p = dd; *p;) {
		const char *e = strchr(p, ':');
		int l = e ? (int)(e - p) : (int)strlen(p);
		snprintf(dir, sizeof(dir), "%.*s/applications", l, p);
		scan_dir(dir, "");
		if (!e) break;
		p = e + 1;
	}
	/* drop the hidden placeholders, sort by name */
	int k = 0;
	for (int i = 0; i < m.napps; i++) {
		if (m.apps[i].name) m.apps[k++] = m.apps[i];
		else free(m.apps[i].id);
	}
	m.napps = k;
	qsort(m.apps, m.napps, sizeof(struct app), by_name);

	/* Pinned: "pinned = a.desktop;b.desktop" in xde.conf, then fill alphabetically. */
	char pins[2048];
	themefile_conf_get(b.conf, "pinned", pins, sizeof(pins),
		"org.xplora.Xplora.desktop;xplora.desktop;foot.desktop;firefox.desktop;"
		"chromium.desktop;google-chrome.desktop;org.kde.konsole.desktop");
	m.npinned = 0;
	for (char *t = strtok(pins, ";"); t && m.npinned < COLS * ROWS; t = strtok(NULL, ";")) {
		for (int i = 0; i < m.napps; i++) {
			if (!strcmp(m.apps[i].id, t)) { m.pinned[m.npinned++] = i; break; }
		}
	}
	for (int i = 0; i < m.napps && m.npinned < COLS * ROWS; i++) {
		bool dup = false;
		for (int j = 0; j < m.npinned; j++) dup |= m.pinned[j] == i;
		if (!dup) m.pinned[m.npinned++] = i;
	}
}

static void free_apps(void) {
	for (int i = 0; i < m.napps; i++) {
		free(m.apps[i].id); free(m.apps[i].name); free(m.apps[i].exec);
		free(m.apps[i].icon); free(m.apps[i].hay); free(m.apps[i].path);
	}
	free(m.apps);
	m.apps = NULL;
	m.napps = m.npinned = m.nres = 0;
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
}

/* ---------- launching ---------- */

static void launch(struct app *a) {
	/* Strip field codes (%f %F %u %U %i %c %k ...), %% -> % ; the rest is
	 * shell compatible quoting for practical Exec lines. */
	size_t n = strlen(a->exec);
	char *cmd = malloc(n + 1), *o = cmd;
	for (const char *p = a->exec; *p; p++) {
		if (*p == '%' && p[1]) {
			if (p[1] == '%') *o++ = '%';
			p++;
			continue;
		}
		*o++ = *p;
	}
	*o = 0;
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		if (fork() == 0) {
			const char *home = getenv("HOME");
			if (home && chdir(home) < 0) { /* stay where we are */ }
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			if (a->terminal) {
				const char *term = getenv("TERMINAL");
				if (!term) term = "foot";
				execlp(term, term, "-e", "/bin/sh", "-c", cmd, (void *)NULL);
			} else {
				execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
			}
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0) waitpid(pid, NULL, 0);
	free(cmd);
}

static void activate(struct app *a) {
	void (*pick)(const char *, const char *) = m.pick;
	m.pick = NULL;
	if (pick) { if (a->path) pick(a->path, a->name); }
	else launch(a);
	menu_close();
}

/* ---------- geometry ---------- */

static int grid_x(int i) { return PAD + (i % COLS) * ((MW - 2 * PAD) / COLS); }
static int grid_y(int i) { return 124 + (i / COLS) * CELL_H; }
static int cell_w(void) { return (MW - 2 * PAD) / COLS; }

static int hit(double x, double y) {
	if (m.query[0]) {
		for (int i = 0; i < m.nres; i++) {
			int ry = 120 + i * ROW_H;
			if (x >= PAD - 8 && x < MW - PAD + 8 && y >= ry && y < ry + ROW_H) return i;
		}
	} else {
		for (int i = 0; i < m.npinned; i++) {
			int cx = grid_x(i), cy = grid_y(i);
			if (x >= cx && x < cx + cell_w() && y >= cy && y < cy + CELL_H - 4) return i;
		}
	}
	return -1;
}

static struct app *app_at(int i) {
	if (i < 0) return NULL;
	if (m.query[0]) return i < m.nres ? &m.apps[m.res[i]] : NULL;
	return i < m.npinned ? &m.apps[m.pinned[i]] : NULL;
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

static void draw(void) {
	if (!m.open || !m.configured) return;
	if (m.frame_pending) { m.dirty = true; return; }
	struct buf *x = shm_buf(m.bufs, MW, MH);
	if (!x) { m.dirty = true; return; }
	struct canvas c = { x->px, MW, MH };
	const struct xde_theme *t = &b.theme;
	memset(c.px, 0, (size_t)MW * MH * 4);
	/* panel with 1 px border, rounded 8 like Win11 flyouts */
	paint_rrect(&c, 0, 0, MW, MH, 8, t->menu_border);
	paint_rrect(&c, 1, 1, MW - 2, MH - 2, 7, t->menu_bg);

	/* search field */
	int fx = PAD, fy = 24, fw = MW - 2 * PAD, fh = 36;
	paint_rrect(&c, fx, fy, fw, fh, fh / 2.0f, t->menu_field_border);
	paint_rrect(&c, fx + 1, fy + 1, fw - 2, fh - 2, fh / 2.0f - 1, t->menu_field);
	if (m.query[0]) paint_rrect(&c, fx + 16, fy + fh - 2, fw - 32, 2, 1, t->accent);
	draw_magnifier(&c, fx + 22, fy + fh / 2.0f - 1, t->bar_fg2);
	int asc = m.f14 ? m.f14->ascent : 12;
	int base = fy + (fh + asc) / 2 - 1;
	if (m.query[0]) {
		int tw = paint_text(&c, m.f14, m.query, fx + 40, base, fx + fw - 16, t->bar_fg);
		paint_fill(&c, fx + 41 + tw, fy + 9, 1, fh - 18, premul(t->bar_fg, 1));
	} else {
		paint_fill(&c, fx + 40, fy + 9, 1, fh - 18, premul(t->bar_fg, 1));
		paint_text(&c, m.f14, "Search for apps", fx + 44, base, fx + fw - 16, t->bar_fg2);
	}

	int hasc = m.f14b ? m.f14b->ascent : 12;
	if (!m.query[0]) {
		paint_text(&c, m.f14b, m.pick ? "New shortcut: pick an app or search" : "Pinned", PAD + 12, 92 + hasc, MW, t->bar_fg);
		for (int i = 0; i < m.npinned; i++) {
			struct app *a = &m.apps[m.pinned[i]];
			int cx = grid_x(i), cy = grid_y(i), cw = cell_w();
			if (i == m.sel || i == m.hover) {
				paint_rrect(&c, cx, cy, cw, CELL_H - 4, 4,
					i == m.press && i == m.hover ? t->bar_press : t->menu_sel);
			}
			draw_app_icon(&c, cx + (cw - 32) / 2, cy + 12, 32, a->name, a->icon);
			text_ellipsized(&c, b.font, a->name, cx + cw / 2, cy + 64, cw - 8, t->bar_fg, true);
		}
	} else if (m.nres) {
		paint_text(&c, m.f14b, "Best match", PAD + 12, 92 + hasc, MW, t->bar_fg);
		for (int i = 0; i < m.nres; i++) {
			struct app *a = &m.apps[m.res[i]];
			int ry = 120 + i * ROW_H;
			if (i == m.sel || i == m.hover) {
				paint_rrect(&c, PAD - 8, ry, MW - 2 * PAD + 16, ROW_H - 4, 4,
					i == m.press && i == m.hover ? t->bar_press : t->menu_sel);
				if (i == m.sel) paint_rrect(&c, PAD - 8, ry + 11, 3, ROW_H - 26, 1.5f, t->accent);
			}
			draw_app_icon(&c, PAD + 4, ry + 6, 28, a->name, a->icon);
			text_ellipsized(&c, m.f14, a->name, PAD + 44, ry + 20 + asc / 2 - 1,
				MW - 2 * PAD - 60, t->bar_fg, false);
		}
	} else {
		char msg[300];
		snprintf(msg, sizeof(msg), "No results for \"%s\"", m.query);
		text_ellipsized(&c, m.f14, msg, MW / 2, 160, MW - 2 * PAD, t->bar_fg2, true);
	}

	/* footer: user */
	int fty = MH - FOOT_H;
	paint_fill(&c, 1, fty, MW - 2, 1, premul(t->menu_border, 1));
	struct passwd *pw = getpwuid(getuid());
	const char *user = pw && pw->pw_gecos && pw->pw_gecos[0] && pw->pw_gecos[0] != ',' ?
		pw->pw_gecos : pw ? pw->pw_name : "?";
	char uname[64];
	snprintf(uname, sizeof(uname), "%s", user);
	uname[strcspn(uname, ",")] = 0;
	int ux = PAD + 16, uy = fty + FOOT_H / 2;
	paint_rrect(&c, ux, uy - 16, 32, 32, 16, t->accent);
	char ini[2] = { (char)toupper((unsigned char)uname[0]), 0 };
	int iw = paint_text_width(m.f14b, ini);
	paint_text(&c, m.f14b, ini, ux + 16 - iw / 2, uy + hasc / 2 - 1, MW, 0xffffffff);
	paint_text(&c, b.font, uname, ux + 44, uy + (b.font ? b.font->ascent : 12) / 2 - 1, MW,
		t->bar_fg);

	wl_surface_attach(m.surf, x->wl, 0, 0);
	wl_surface_damage_buffer(m.surf, 0, 0, MW, MH);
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
		m.f14 = paint_font(b.datadir, "pixelsize=14");
		m.f14b = paint_font(b.datadir, "pixelsize=14:weight=semibold");
	}
	load_apps();
	m.query[0] = 0;
	m.sel = m.hover = m.press = -1;
	m.surf = wl_compositor_create_surface(b.comp);
	m.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, m.surf, NULL,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-start");
	zwlr_layer_surface_v1_add_listener(m.ls, &mls_listener, NULL);
	zwlr_layer_surface_v1_set_size(m.ls, MW, MH);
	zwlr_layer_surface_v1_set_anchor(m.ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
	zwlr_layer_surface_v1_set_margin(m.ls, 0, 0, 12, 0);
	zwlr_layer_surface_v1_set_keyboard_interactivity(m.ls,
		ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	wl_surface_commit(m.surf);
	m.open = true;
	m.configured = m.frame_pending = m.dirty = false;
}

void menu_close(void) {
	m.pick = NULL;
	if (!m.open) return;
	if (b.ptr_surf == m.surf) b.ptr_surf = NULL;
	zwlr_layer_surface_v1_destroy(m.ls);
	wl_surface_destroy(m.surf);
	m.ls = NULL;
	m.surf = NULL;
	shm_bufs_free(m.bufs);
	m.bufs[0].busy = m.bufs[1].busy = false;
	free_apps();
	m.open = false;
	/* give back what the scan touched */
	malloc_trim(0);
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
	if (h != m.hover) { m.hover = h; draw(); }
}
void menu_leave(void) {
	m.press = -1;
	if (m.hover != -1) { m.hover = -1; draw(); }
}
void menu_button(bool pressed) {
	int h = hit(m.mx, m.my);
	if (pressed) {
		m.press = h;
		draw();
		return;
	}
	struct app *a = (h >= 0 && h == m.press) ? app_at(h) : NULL;
	m.press = -1;
	if (a) {
		activate(a);
	} else {
		draw();
	}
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
	/* Win11: the menu closes when something else takes focus. */
	if (menu_owns(s)) menu_close();
	if (qs_owns(s)) qs_close();
	if (tray_owns(s)) tray_menu_close();
	if (panel_owns(s)) panel_close();
}

static void move_sel(int dx, int dy) {
	if (m.query[0]) {
		if (!m.nres) return;
		int s = m.sel + dy + dx;
		m.sel = s < 0 ? 0 : s >= m.nres ? m.nres - 1 : s;
	} else {
		if (!m.npinned) return;
		if (m.sel < 0) { m.sel = 0; return; }
		int s = m.sel + dx + dy * COLS;
		if (s >= 0 && s < m.npinned) m.sel = s;
	}
}

static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key,
		uint32_t state) {
	if (!m.state || state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(m.state, key + 8);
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
	if (!m.open) return;
	switch (sym) {
	case XKB_KEY_Escape:
		if (m.query[0]) { m.query[0] = 0; m.sel = -1; m.hover = -1; draw(); }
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
	case XKB_KEY_BackSpace: {
		size_t n = strlen(m.query);
		if (!n) return;
		do n--; while (n > 0 && ((unsigned char)m.query[n] & 0xc0) == 0x80);
		m.query[n] = 0;
		if (m.query[0]) search(); else m.sel = -1;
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
