/* Taskbar pinned apps (bar.conf "taskpins = a.desktop;b.desktop") and the right
 * click menu of a taskbar button (Pin/Unpin, New window, Close window).
 * Desktop files are read once per pin change; matching a window to a pin is a
 * few string compares, so the bar does it on every layout. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>
#include "shell.h"
#include "pins.h"

static struct pin pins[MAXPIN];
static int npins;

int pins_n(void) { return npins; }
const struct pin *pins_get(int i) { return i >= 0 && i < npins ? &pins[i] : NULL; }

static int app_dirs(char out[][512], int max) {
	const char *home = getenv("HOME"), *dh = getenv("XDG_DATA_HOME"), *dd = getenv("XDG_DATA_DIRS");
	int n = 0;
	if (dh && *dh) snprintf(out[n++], 512, "%s/applications", dh);
	else if (home) snprintf(out[n++], 512, "%s/.local/share/applications", home);
	if (home) snprintf(out[n++], 512, "%s/.local/share/flatpak/exports/share/applications", home);
	snprintf(out[n++], 512, "/var/lib/flatpak/exports/share/applications");
	char dirs[2048];
	snprintf(dirs, sizeof(dirs), "%s", dd && *dd ? dd : "/usr/local/share:/usr/share");
	char *sv;
	for (char *s = strtok_r(dirs, ":", &sv); s && n < max; s = strtok_r(NULL, ":", &sv)) snprintf(out[n++], 512, "%s/applications", s);
	return n;
}

static bool read_desktop(const char *path, struct pin *p) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	char line[2048];
	bool in = false;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') { if (in) break; in = !strcmp(line, "[Desktop Entry]"); continue; }
		if (!in) continue;
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		const char *k = line, *v = eq + 1;
		if (!strcmp(k, "Name") && !p->name[0]) snprintf(p->name, sizeof(p->name), "%s", v);
		else if (!strcmp(k, "Exec") && !p->exec[0]) snprintf(p->exec, sizeof(p->exec), "%s", v);
		else if (!strcmp(k, "Icon") && !p->icon[0]) snprintf(p->icon, sizeof(p->icon), "%s", v);
		else if (!strcmp(k, "StartupWMClass")) snprintf(p->wmclass, sizeof(p->wmclass), "%s", v);
		else if (!strcmp(k, "Terminal")) p->terminal = !strcmp(v, "true");
	}
	fclose(f);
	return p->exec[0] != 0;
}

static bool find_desktop(const char *id, struct pin *p) {
	char dirs[10][512], path[800];
	int nd = app_dirs(dirs, 10);
	for (int d = 0; d < nd; d++) {
		snprintf(path, sizeof(path), "%s/%s", dirs[d], id);
		if (access(path, R_OK) == 0 && read_desktop(path, p)) return true;
	}
	return false;
}

void pins_load(void) {
	char v[2048];
	themefile_conf_get(b.bar_conf, "taskpins", v, sizeof(v), "");
	npins = 0;
	char *sv;
	for (char *t = strtok_r(v, ";", &sv); t && npins < MAXPIN; t = strtok_r(NULL, ";", &sv)) {
		struct pin *p = &pins[npins];
		memset(p, 0, sizeof(*p));
		snprintf(p->id, sizeof(p->id), "%s", t);
		if (find_desktop(t, p)) npins++;
	}
}

static void save(void) {
	char v[2048] = "";
	size_t used = 0;
	for (int i = 0; i < npins && used < sizeof(v); i++)
		used += snprintf(v + used, sizeof(v) - used, "%s;", pins[i].id);
	themefile_conf_set(b.bar_conf, "taskpins", v);
}

/* org.kde.dolphin.desktop vs app_id "org.kde.dolphin" or "dolphin"; Electron/X11 by WM class */
static bool id_matches(const char *desktop_id, const char *wmclass, const char *app_id) {
	if (!app_id || !*app_id) return false;
	char base[160];
	snprintf(base, sizeof(base), "%s", desktop_id);
	char *dot = strstr(base, ".desktop");
	if (dot) *dot = 0;
	if (!strcasecmp(base, app_id)) return true;
	if (wmclass && *wmclass && !strcasecmp(wmclass, app_id)) return true;
	const char *last = strrchr(base, '.');
	if (last && !strcasecmp(last + 1, app_id)) return true;
	const char *alast = strrchr(app_id, '.');
	if (alast && !strcasecmp(alast + 1, base)) return true;
	return false;
}
bool pins_match(int i, const char *app_id) {
	return i >= 0 && i < npins && id_matches(pins[i].id, pins[i].wmclass, app_id);
}
int pins_index_of_app(const char *app_id) {
	for (int i = 0; i < npins; i++) if (pins_match(i, app_id)) return i;
	return -1;
}

/* desktop id of a running window (app_id), "" if none is found */
bool pins_desktop_for_app(const char *app_id, char *out, size_t n) {
	if (!app_id || !*app_id) return false;
	char dirs[10][512], path[800];
	int nd = app_dirs(dirs, 10);
	char lower[160];
	snprintf(lower, sizeof(lower), "%s", app_id);
	for (char *p = lower; *p; p++) *p = tolower((unsigned char)*p);
	const char *tries[] = { app_id, lower };
	for (int t = 0; t < 2; t++)
		for (int d = 0; d < nd; d++) {
			snprintf(path, sizeof(path), "%s/%s.desktop", dirs[d], tries[t]);
			if (access(path, R_OK) == 0) { snprintf(out, n, "%s.desktop", tries[t]); return true; }
		}
	for (int d = 0; d < nd; d++) {
		DIR *dir = opendir(dirs[d]);
		if (!dir) continue;
		struct dirent *e;
		while ((e = readdir(dir))) {
			size_t l = strlen(e->d_name);
			if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
			struct pin p = { 0 };
			snprintf(path, sizeof(path), "%s/%s", dirs[d], e->d_name);
			bool cheap = id_matches(e->d_name, NULL, app_id);
			if (!cheap && !(read_desktop(path, &p) && p.wmclass[0] && !strcasecmp(p.wmclass, app_id))) continue;
			snprintf(out, n, "%s", e->d_name);
			closedir(dir);
			return true;
		}
		closedir(dir);
	}
	return false;
}

bool pins_has(const char *desktop_id) {
	for (int i = 0; i < npins; i++) if (!strcmp(pins[i].id, desktop_id)) return true;
	return false;
}
void pins_toggle(const char *desktop_id) {
	for (int i = 0; i < npins; i++)
		if (!strcmp(pins[i].id, desktop_id)) {
			memmove(&pins[i], &pins[i + 1], (npins - i - 1) * sizeof(*pins));
			npins--;
			save();
			draw_bar();
			return;
		}
	if (npins >= MAXPIN) return;
	struct pin *p = &pins[npins];
	memset(p, 0, sizeof(*p));
	snprintf(p->id, sizeof(p->id), "%s", desktop_id);
	if (!find_desktop(desktop_id, p)) return;
	npins++;
	save();
	draw_bar();
}
void pins_move(int from, int to) {
	if (from < 0 || from >= npins || to < 0 || to >= npins || from == to) return;
	struct pin p = pins[from];
	if (from < to) memmove(&pins[from], &pins[from + 1], (to - from) * sizeof(p));
	else memmove(&pins[to + 1], &pins[to], (from - to) * sizeof(p));
	pins[to] = p;
	save();
	draw_bar();
}

/* same Exec handling as the Start menu: field codes dropped, double fork */
void pins_launch(int i) {
	if (i < 0 || i >= npins) return;
	struct pin *p = &pins[i];
	char cmd[512], *o = cmd;
	for (const char *s = p->exec; *s && o < cmd + sizeof(cmd) - 1; s++) {
		if (*s == '%' && s[1]) { if (s[1] == '%') *o++ = '%'; s++; continue; }
		*o++ = *s;
	}
	*o = 0;
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		if (fork() == 0) {
			const char *home = getenv("HOME");
			if (home && chdir(home) < 0) {}
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			if (p->terminal) {
				const char *term = getenv("TERMINAL");
				if (!term) term = "foot";
				execlp(term, term, "-e", "/bin/sh", "-c", cmd, (void *)NULL);
			} else execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0) waitpid(pid, NULL, 0);
}

/* ---------- right click menu of a taskbar button ---------- */
#define TM_W 220
#define TM_ROW 36
static struct {
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct buf bufs[2];
	bool configured;
	int hover, press, n;
	int act[4];          /* TM_* per row */
	char label[4][64];
	char desktop[160];   /* desktop id of the button (may be "") */
	int pin, win;        /* indices, -1 none */
	double mx, my;
} tm = { .hover = -1, .press = -1 };
enum { TM_PIN, TM_UNPIN, TM_NEW, TM_CLOSE };

bool taskmenu_open(void) { return tm.surf != NULL; }
bool taskmenu_owns(struct wl_surface *s) { return s && s == tm.surf; }

static void tm_draw(void) {
	if (!tm.surf || !tm.configured) return;
	int h = tm.n * TM_ROW + 8;
	struct buf *x = shm_buf(tm.bufs, TM_W, h);
	if (!x) return;
	struct canvas c = { x->px, TM_W, h };
	memset(x->px, 0, x->size);
	paint_rrect(&c, 0, 0, TM_W, h, 8, b.theme.menu_border);
	paint_rrect(&c, 1, 1, TM_W - 2, h - 2, 7, b.theme.menu_bg);
	int asc = b.font ? b.font->ascent : 10;
	for (int i = 0; i < tm.n; i++) {
		int y = 4 + i * TM_ROW;
		if (tm.hover == i) paint_rrect(&c, 4, y, TM_W - 8, TM_ROW, 4, b.theme.menu_sel);
		paint_text(&c, b.font, tm.label[i], 16, y + TM_ROW / 2 + asc / 2 - 1, TM_W - 8, b.theme.bar_fg);
	}
	wl_surface_attach(tm.surf, x->wl, 0, 0);
	wl_surface_damage_buffer(tm.surf, 0, 0, TM_W, h);
	wl_surface_commit(tm.surf);
	x->busy = true;
}
static void tm_configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	tm.configured = true;
	tm_draw();
}
static void tm_closed(void *d, struct zwlr_layer_surface_v1 *ls) { taskmenu_close(); }
static const struct zwlr_layer_surface_v1_listener tm_l = { tm_configure, tm_closed };

void taskmenu_close(void) {
	if (!tm.surf) return;
	if (b.ptr_surf == tm.surf) b.ptr_surf = NULL;
	zwlr_layer_surface_v1_destroy(tm.ls);
	wl_surface_destroy(tm.surf);
	shm_bufs_free(tm.bufs);
	tm.surf = NULL; tm.ls = NULL; tm.configured = false;
	tm.hover = tm.press = -1;
}

/* along = position of the button along the bar, in bar coordinates */
void taskmenu_show(int pin, int win, const char *app_id, int along) {
	taskmenu_close();
	tm.pin = pin; tm.win = win; tm.n = 0;
	tm.desktop[0] = 0;
	if (pin >= 0) snprintf(tm.desktop, sizeof(tm.desktop), "%s", pins[pin].id);
	else pins_desktop_for_app(app_id, tm.desktop, sizeof(tm.desktop));
	if (tm.desktop[0]) {
		bool pinned = pins_has(tm.desktop);
		tm.act[tm.n] = pinned ? TM_UNPIN : TM_PIN;
		snprintf(tm.label[tm.n++], 64, "%s", pinned ? "Unpin from taskbar" : "Pin to taskbar");
		tm.act[tm.n] = TM_NEW;
		snprintf(tm.label[tm.n++], 64, "%s", win >= 0 ? "New window" : "Open");
	}
	if (win >= 0) { tm.act[tm.n] = TM_CLOSE; snprintf(tm.label[tm.n++], 64, "Close window"); }
	if (!tm.n) return;
	tm.surf = wl_compositor_create_surface(b.comp);
	tm.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, tm.surf, b.active_output,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-taskmenu");
	zwlr_layer_surface_v1_add_listener(tm.ls, &tm_l, NULL);
	zwlr_layer_surface_v1_set_size(tm.ls, TM_W, tm.n * TM_ROW + 8);
	static const uint32_t edge[] = { ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT, ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT };
	uint32_t a = edge[bar_pos] | (bar_vertical ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP : ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
	zwlr_layer_surface_v1_set_anchor(tm.ls, a);
	int off = along - (bar_vertical ? (tm.n * TM_ROW + 8) / 2 : TM_W / 2);
	if (off < 8) off = 8;
	if (bar_vertical) bar_margin(tm.ls, off, 8, 8, 8);
	else bar_margin(tm.ls, 8, 8, 8, off);
	zwlr_layer_surface_v1_set_keyboard_interactivity(tm.ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	wl_surface_commit(tm.surf);
}
static int tm_hit(double x, double y) {
	if (x < 4 || x >= TM_W - 4 || y < 4) return -1;
	int i = (int)(y - 4) / TM_ROW;
	return i < tm.n ? i : -1;
}
void taskmenu_motion(double x, double y) {
	tm.mx = x; tm.my = y;
	int h = tm_hit(x, y);
	if (h != tm.hover) { tm.hover = h; tm_draw(); }
}
void taskmenu_button(bool pressed) {
	int h = tm_hit(tm.mx, tm.my);
	if (pressed) { tm.press = h; return; }
	if (h < 0 || h != tm.press) return;
	int act = tm.act[h], pin = tm.pin, win = tm.win;
	char desk[160];
	snprintf(desk, sizeof(desk), "%s", tm.desktop);
	taskmenu_close();
	if (act == TM_PIN || act == TM_UNPIN) pins_toggle(desk);
	else if (act == TM_NEW) {
		int i = pin;
		if (i < 0) { pins_toggle(desk); i = pins_n() - 1; pins_launch(i); pins_toggle(desk); }
		else pins_launch(i);
	} else if (act == TM_CLOSE && win >= 0 && win < b.nwin) zwlr_foreign_toplevel_handle_v1_close(b.wins[win].h);
	draw_bar();
}
void taskmenu_dump(FILE *f) {
	fprintf(f, "taskmenu\t%d\n", tm.surf ? tm.n : 0);
	for (int i = 0; tm.surf && i < tm.n; i++) fprintf(f, "tmrow\t%d\t%d\t%s\n", i, 4 + i * TM_ROW + TM_ROW / 2, tm.label[i]);
	fprintf(f, "pins\t%d\n", npins);
	for (int i = 0; i < npins; i++) fprintf(f, "pin\t%d\t%s\n", i, pins[i].id);
}
