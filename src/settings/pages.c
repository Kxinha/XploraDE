/* Settings pages: Default apps, Startup apps, Power & lock, plus the night
 * light and virtual desktop cards. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "ui.h"
#include "../common/apps.h"
#include "../common/icons.h"

enum {
	H_KIND = 2000,       /* +kind: Change */
	H_PICK_SYS = 2050,   /* same as the other desktops */
	H_ST_ADD = 2060, H_ST_CANCEL,
	H_PW_SCREEN = 2100, H_PW_LOCK = 2102, H_PW_SLEEP = 2104, H_PW_ONSLEEP = 2106,
	H_NL_MODE = 2110,    /* +k */
	H_NL_TEMP = 2120, H_NL_FROM = 2122, H_NL_TO = 2124,
	H_WS = 2130,
	H_ST_TOGGLE = 2200,  /* +i */
	H_ST_DEL = 2400,     /* +i */
	H_PICK = 3000,       /* +i: a program of the open list */
};

static struct {
	struct app *apps;    /* installed programs, while a page needs them */
	int napps;
	bool loaded;
	int open;            /* kind whose list is open, -1 none */
	struct app *st;      /* startup entries */
	int nst;
	bool st_loaded, adding;
} P = { .open = -1 };

static void load_apps(void) {
	if (P.loaded) return;
	icons_set_theme(ui()->conf);
	P.napps = apps_load(&P.apps);
	P.loaded = true;
}
void pages_leave(void) {
	apps_free(P.apps, P.napps);
	apps_free(P.st, P.nst);
	P.apps = P.st = NULL;
	P.napps = P.nst = 0;
	P.loaded = P.st_loaded = P.adding = false;
	P.open = -1;
	icons_clear();
}
static void icon(struct canvas *c, int x, int y, int size, const struct app *a) {
	if (a && a->icon && icon_draw(c, x, y, size, a->icon)) return;
	if (icon_draw_any(c, x, y, size, "application-x-executable;application-default-icon")) return;
	paint_rrect(c, x, y, size, size, size / 5.0f, ui()->t->accent);
}
/* rows far outside the window are not drawn: the lists can be long */
static bool visible(int y, int h) { return y + h > 0 && y < ui()->h; }

/* ---------- Default apps ---------- */

static const struct kind { const char *label, *key, *types; } kinds[] = {
	{ "Web browser", "x-scheme-handler/https;text/html", "x-scheme-handler/https;x-scheme-handler/http;text/html;application/xhtml+xml" },
	{ "Email", "x-scheme-handler/mailto", "x-scheme-handler/mailto;message/rfc822" },
	{ "File manager", "inode/directory", "inode/directory" },
	{ "Terminal", NULL, NULL },
	{ "Text editor", "text/plain", "text/plain;text/markdown;text/x-log;text/x-csrc;text/x-chdr;text/x-python;application/json;"
		"application/xml;text/xml;text/css;application/javascript;text/javascript;application/x-shellscript;application/x-yaml;application/toml" },
	{ "Pictures", "image/png;image/jpeg", "image/png;image/jpeg;image/webp;image/gif;image/bmp;image/tiff;image/svg+xml;image/avif;image/heif;image/jxl" },
	{ "Videos", "video/mp4;video/x-matroska", "video/mp4;video/x-matroska;video/webm;video/quicktime;video/x-msvideo;video/mpeg;video/ogg;video/x-flv;video/3gpp" },
	{ "Music", "audio/mpeg;audio/flac", "audio/mpeg;audio/flac;audio/x-flac;audio/x-wav;audio/wav;audio/ogg;audio/x-vorbis+ogg;audio/x-opus+ogg;audio/mp4;audio/aac;audio/x-m4a" },
	{ "PDF documents", "application/pdf", "application/pdf" },
	{ "Archives", "application/zip;application/x-7z-compressed", "application/zip;application/x-7z-compressed;application/x-tar;application/x-compressed-tar;"
		"application/x-xz-compressed-tar;application/x-zstd-compressed-tar;application/vnd.rar;application/gzip" },
};
#define NKIND ((int)(sizeof(kinds) / sizeof(kinds[0])))

static bool fits(const struct app *a, const struct kind *k) {
	if (k->key) return apps_list_any(a->mime, k->key);
	return apps_list_any(a->cats, "TerminalEmulator") && !strstr(a->id, "-server.desktop");
}
/* terminal programs are kept as the command to run: "konsole", "flatpak run x.y" */
static char *term_cmd(const struct app *a) {
	char *s = app_command(a->exec, NULL);
	for (size_t n = strlen(s); n && s[n - 1] == ' ';) s[--n] = 0;
	return s;
}
static bool current(const struct kind *k, struct app *a) {
	if (k->key) {
		char type[64];
		snprintf(type, sizeof(type), "%.*s", (int)strcspn(k->key, ";"), k->key);
		return app_default(type, a);
	}
	char t[256];
	app_terminal(t, sizeof(t));
	for (int i = 0; i < P.napps; i++) {
		if (!fits(&P.apps[i], k)) continue;
		char *s = term_cmd(&P.apps[i]);
		const char *b = strrchr(s, '/');
		bool same = !strcmp(s, t) || (b && !strcmp(b + 1, t));
		free(s);
		if (same) {
			*a = (struct app){ .id = strdup(P.apps[i].id), .name = strdup(P.apps[i].name),
				.icon = P.apps[i].icon ? strdup(P.apps[i].icon) : NULL };
			return true;
		}
	}
	return false;
}

int page_defaults(struct canvas *c, int x0, int y, int cw) {
	const struct ui *u = ui();
	const struct xde_theme *t = u->t;
	load_apps();
	ui_text(c, u->small, "What opens links, folders and files. Only this desktop changes, KDE and others keep theirs.",
		x0 + 4, y + 6, x0 + cw, t->bar_fg2);
	y += 24;
	for (int k = 0; k < NKIND; k++) {
		struct app cur;
		bool have = current(&kinds[k], &cur);
		int n = 0;
		if (P.open == k) for (int i = 0; i < P.napps; i++) n += fits(&P.apps[i], &kinds[k]);
		int h = 60 + (P.open == k ? (n + 1) * 44 + 4 : 0);
		if (visible(y, h)) {
			ui_card(c, x0, y, cw, h);
			if (have) icon(c, x0 + 18, y + 14, 32, &cur);
			ui_text(c, u->font, kinds[k].label, x0 + 66, y + 22, x0 + cw - 140, t->bar_fg);
			ui_text(c, u->small, have ? cur.name : "Nothing installed for this", x0 + 66, y + 41, x0 + cw - 140, t->bar_fg2);
			ui_button(c, x0 + cw - 116, y + 14, 96, P.open == k ? "Close" : "Change", false, H_KIND + k);
		}
		int ry = y + 60;
		for (int i = -1; P.open == k && i < P.napps; i++) {
			if (i >= 0 && !fits(&P.apps[i], &kinds[k])) continue;
			int id = i < 0 ? H_PICK_SYS : H_PICK + i;
			if (visible(ry, 44)) {
				ui_sep(c, x0, ry, cw);
				if (u->hover == id) paint_rrect(c, x0 + 4, ry + 3, cw - 8, 38, 4, t->menu_sel);
				if (i < 0) {
					ui_text(c, u->font, kinds[k].key ? "Same as my other desktops" : "Automatic", x0 + 66, ry + 22, x0 + cw - 20, t->bar_fg);
				} else {
					ui_radio(c, x0 + 34, ry + 22, have && !strcmp(cur.id, P.apps[i].id));
					icon(c, x0 + 62, ry + 10, 24, &P.apps[i]);
					ui_text(c, u->font, P.apps[i].name, x0 + 98, ry + 22, x0 + cw - 20, t->bar_fg);
				}
				ui_hit(x0, ry, cw, 44, id);
			}
			ry += 44;
		}
		if (have) app_clear(&cur);
		y += h + 8;
	}
	return y;
}

static void pick_default(int i) {
	const struct kind *k = &kinds[P.open];
	const struct app *a = i >= 0 ? &P.apps[i] : NULL;
	if (k->types) app_set_default(a, k->types);
	else {
		char *s = a ? term_cmd(a) : strdup("");
		themefile_conf_set(ui()->conf, "terminal", s);
		free(s);
	}
	P.open = -1;
}

/* ---------- Startup apps ---------- */

static void load_startup(void) {
	if (P.st_loaded) return;
	icons_set_theme(ui()->conf);
	P.nst = autostart_load(&P.st);
	if (P.nst > 200) P.nst = 200;
	P.st_loaded = true;
}
static bool in_startup(const char *id) {
	for (int i = 0; i < P.nst; i++) if (!strcmp(P.st[i].id, id)) return true;
	return false;
}

int page_startup(struct canvas *c, int x0, int y, int cw) {
	const struct ui *u = ui();
	const struct xde_theme *t = u->t;
	load_startup();
	ui_text(c, u->small, "Programs that open by themselves when you sign in to Xplora DE.", x0 + 4, y + 6, x0 + cw - 150, t->bar_fg2);
	ui_button(c, x0 + cw - 130, y - 8, 130, P.adding ? "Cancel" : "Add program", !P.adding, P.adding ? H_ST_CANCEL : H_ST_ADD);
	y += 36;
	if (P.adding) {
		load_apps();
		int n = 0;
		for (int i = 0; i < P.napps; i++) n += !in_startup(P.apps[i].id);
		ui_card(c, x0, y, cw, n * 44 + 8);
		y += 4;
		for (int i = 0; i < P.napps; i++) {
			if (in_startup(P.apps[i].id)) continue;
			if (visible(y, 44)) {
				if (u->hover == H_PICK + i) paint_rrect(c, x0 + 4, y + 2, cw - 8, 40, 4, t->menu_sel);
				icon(c, x0 + 20, y + 10, 24, &P.apps[i]);
				ui_text(c, u->font, P.apps[i].name, x0 + 60, y + 22, x0 + cw - 20, t->bar_fg);
				ui_hit(x0, y, cw, 44, H_PICK + i);
			}
			y += 44;
		}
		return y + 16;
	}
	if (!P.nst) {
		ui_card(c, x0, y, cw, 64);
		ui_text(c, u->font, "Nothing starts by itself.", x0 + 20, y + 32, x0 + cw, t->bar_fg2);
		return y + 80;
	}
	ui_card(c, x0, y, cw, 60 * P.nst);
	for (int i = 0; i < P.nst; i++) {
		int ry = y + i * 60;
		const struct app *a = &P.st[i];
		if (!visible(ry, 60)) continue;
		if (i) ui_sep(c, x0, ry, cw);
		icon(c, x0 + 18, ry + 14, 32, a);
		int maxx = x0 + cw - (a->ours ? 180 : 80);
		ui_text(c, u->font, a->name, x0 + 66, ry + 22, maxx, t->bar_fg);
		ui_text(c, u->small, a->exec, x0 + 66, ry + 41, maxx, t->bar_fg2);
		if (a->ours) ui_button(c, x0 + cw - 160, ry + 14, 84, "Remove", false, H_ST_DEL + i);
		ui_toggle(c, x0 + cw - 60, ry + 20, a->on, H_ST_TOGGLE + i);
	}
	y += 60 * P.nst + 20;
	ui_text(c, u->small, "Turning one off here does not change what starts in KDE or other desktops.", x0 + 4, y, x0 + cw, t->bar_fg2);
	return y + 24;
}

/* ---------- Power & lock ---------- */

static const int mins[] = { 0, 1, 2, 3, 5, 10, 15, 20, 30, 45, 60, 90, 120, 180 };
#define NMIN ((int)(sizeof(mins) / sizeof(mins[0])))
static const char *min_label(int m, char *out, size_t n) {
	if (!m) snprintf(out, n, "Never");
	else if (m >= 60 && m % 60 == 0) snprintf(out, n, "%d hour%s", m / 60, m > 60 ? "s" : "");
	else snprintf(out, n, "%d min", m);
	return out;
}
static void set_int(const char *key, int v) {
	char s[16];
	snprintf(s, sizeof(s), "%d", v);
	themefile_conf_set(ui()->conf, key, s);
}
/* Never sits after the longest time: "+" from 3 hours ends there, "-" comes back */
static void step_min(const char *key, int def, int d) {
	int cur = ui_conf_int(key, def), i;
	if (!cur) i = NMIN;
	else for (i = 1; i < NMIN - 1 && mins[i] < cur; i++) {}
	i += d;
	if (i < 1) i = 1;
	set_int(key, i >= NMIN ? 0 : mins[i]);
}

int page_power(struct canvas *c, int x0, int y, int cw) {
	const struct ui *u = ui();
	char v[32];
	y += 8;
	ui_text(c, u->semi, "When nobody is using the computer", x0 + 4, y, x0 + cw, u->t->bar_fg);
	y += 16;
	ui_card(c, x0, y, cw, 64 * 3);
	int ry = ui_stepper(c, x0, y, cw, "Turn off the screen", "Any key or mouse move turns it back on",
		min_label(ui_conf_int("idle_screen_off", 10), v, sizeof(v)), H_PW_SCREEN);
	ui_sep(c, x0, ry, cw);
	ry = ui_stepper(c, x0, ry, cw, "Lock", "Asks for your password to come back",
		min_label(ui_conf_int("idle_lock", 15), v, sizeof(v)), H_PW_LOCK);
	ui_sep(c, x0, ry, cw);
	ry = ui_stepper(c, x0, ry, cw, "Sleep", "Suspends the computer, everything stays open",
		min_label(ui_conf_int("idle_suspend", 0), v, sizeof(v)), H_PW_SLEEP);
	ui_text(c, u->small, "Videos, calls and full screen games keep the computer awake.", x0 + 4, ry + 18, x0 + cw, u->t->bar_fg2);
	y = ry + 52;
	ui_card(c, x0, y, cw, 64);
	return ui_toggle_row(c, x0, y, cw, "Lock before sleeping", "The screen is already locked when the computer wakes up",
		ui_conf_int("lock_on_sleep", 1), H_PW_ONSLEEP) + 12;
}

/* ---------- night light, desktops ---------- */

static int hhmm(const char *key, const char *def) {
	char v[16];
	int h = 0, m = 0;
	themefile_conf_get(ui()->conf, key, v, sizeof(v), def);
	sscanf(v, "%d:%d", &h, &m);
	return (h * 60 + m) % 1440;
}
static int night_mode(void) {
	char v[16];
	themefile_conf_get(ui()->conf, "night_light", v, sizeof(v), "off");
	return !strcmp(v, "on") ? 1 : !strcmp(v, "auto") ? 2 : 0;
}
int night_card(struct canvas *c, int x0, int y, int cw) {
	static const char *modes[] = { "Off", "On", "At night" };
	const struct ui *u = ui();
	int mode = night_mode(), temp = ui_conf_int("night_temp", 4000);
	char v[32];
	ui_text(c, u->semi, "Night light", x0 + 4, y, x0 + cw, u->t->bar_fg);
	y += 16;
	ui_card(c, x0, y, cw, 64 * (mode == 2 ? 4 : mode ? 2 : 1));
	y = ui_choice_row(c, x0, y, cw, "Warmer colors", "Less blue light, easier on the eyes", modes, 3, mode, H_NL_MODE);
	if (mode) {
		ui_sep(c, x0, y, cw);
		snprintf(v, sizeof(v), "%d K", temp);
		y = ui_stepper(c, x0, y, cw, "Color temperature", "Lower is warmer, 6500 K is the normal screen", v, H_NL_TEMP);
	}
	if (mode == 2) {
		int f = hhmm("night_from", "20:00"), o = hhmm("night_to", "07:00");
		ui_sep(c, x0, y, cw);
		snprintf(v, sizeof(v), "%02d:%02d", f / 60, f % 60);
		y = ui_stepper(c, x0, y, cw, "Turn on at", "Every day", v, H_NL_FROM);
		ui_sep(c, x0, y, cw);
		snprintf(v, sizeof(v), "%02d:%02d", o / 60, o % 60);
		y = ui_stepper(c, x0, y, cw, "Turn off at", "Every day", v, H_NL_TO);
	}
	return y + 12;
}
int desks_card(struct canvas *c, int x0, int y, int cw) {
	char v[16];
	int n = ui_conf_int("workspaces", 4);
	snprintf(v, sizeof(v), "%d", n < 1 ? 1 : n > 9 ? 9 : n);
	ui_card(c, x0, y, cw, 64);
	return ui_stepper(c, x0, y, cw, "Virtual desktops", "Super+Ctrl+arrows or numbers switch, add Shift to take the window",
		v, H_WS);
}

static void step_time(const char *key, const char *def, int d) {
	char v[16];
	int m = (hhmm(key, def) / 30 * 30 + d * 30 + 1440) % 1440;
	snprintf(v, sizeof(v), "%02d:%02d", m / 60, m % 60);
	themefile_conf_set(ui()->conf, key, v);
}
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void pages_click(int id) {
	if (id >= H_KIND && id < H_KIND + NKIND) P.open = P.open == id - H_KIND ? -1 : id - H_KIND;
	else if (id == H_PICK_SYS && P.open >= 0) pick_default(-1);
	else if (id >= H_PICK && id < H_PICK + P.napps) {
		if (P.adding) {
			autostart_add(&P.apps[id - H_PICK]);
			pages_leave();
		} else if (P.open >= 0) pick_default(id - H_PICK);
	}
	else if (id == H_ST_ADD) P.adding = true;
	else if (id == H_ST_CANCEL) P.adding = false;
	else if (id >= H_ST_TOGGLE && id < H_ST_TOGGLE + P.nst) {
		struct app *a = &P.st[id - H_ST_TOGGLE];
		if (autostart_set(a->id, !a->on)) a->on = !a->on;
	} else if (id >= H_ST_DEL && id < H_ST_DEL + P.nst) {
		autostart_remove(&P.st[id - H_ST_DEL]);
		pages_leave();
	}
	else if (id == H_PW_SCREEN || id == H_PW_SCREEN + 1) step_min("idle_screen_off", 10, id == H_PW_SCREEN ? -1 : 1);
	else if (id == H_PW_LOCK || id == H_PW_LOCK + 1) step_min("idle_lock", 15, id == H_PW_LOCK ? -1 : 1);
	else if (id == H_PW_SLEEP || id == H_PW_SLEEP + 1) step_min("idle_suspend", 0, id == H_PW_SLEEP ? -1 : 1);
	else if (id == H_PW_ONSLEEP) set_int("lock_on_sleep", !ui_conf_int("lock_on_sleep", 1));
	else if (id >= H_NL_MODE && id < H_NL_MODE + 3) {
		static const char *v[] = { "off", "on", "auto" };
		themefile_conf_set(ui()->conf, "night_light", v[id - H_NL_MODE]);
	}
	else if (id == H_NL_TEMP || id == H_NL_TEMP + 1)
		set_int("night_temp", clampi(ui_conf_int("night_temp", 4000) + (id == H_NL_TEMP ? -250 : 250), 2000, 6500));
	else if (id == H_NL_FROM || id == H_NL_FROM + 1) step_time("night_from", "20:00", id == H_NL_FROM ? -1 : 1);
	else if (id == H_NL_TO || id == H_NL_TO + 1) step_time("night_to", "07:00", id == H_NL_TO ? -1 : 1);
	else if (id == H_WS || id == H_WS + 1)
		set_int("workspaces", clampi(ui_conf_int("workspaces", 4) + (id == H_WS ? -1 : 1), 1, 9));
}
