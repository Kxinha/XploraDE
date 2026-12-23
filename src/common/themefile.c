#include "themefile.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* same colors as data/themes/dark.theme */
static const struct xde_theme fallback = {
	.name = "dark",
	.title_active = 0xff292c30, .title_inactive = 0xff202326, .fg_active = 0xfffcfcfc,
	.fg_inactive = 0xffa1a9b1, .border_active = 0xff565c63, .border_inactive = 0xff3a3e43,
	.btn_hover = 0xfffcfcfc, .btn_press = 0xffa1a9b1, .close_hover = 0xffda4453,
	.close_press = 0xffb03745, .close_fg = 0xfffcfcfc, .desktop = 0xff1b2a38,
	.accent = 0xff3daee9, .link = 0xff3daee9, .bar_bg = 0xff202326,
	.bar_fg = 0xfffcfcfc, .bar_fg2 = 0xffa1a9b1, .bar_hover = 0x2c3daee9,
	.bar_press = 0x503daee9, .bar_border = 0xff43474c, .indicator = 0xff6d757d,
	.menu_bg = 0xff202326, .menu_border = 0xff4b5056, .menu_field = 0xff141618,
	.menu_field_border = 0xff3a3e43, .menu_sel = 0x2a3daee9, .sel_bg = 0x4d3daee9,
	.btn_bg = 0xff292c30, .btn_border = 0xff5a6067,
};

static char *trim(char *s) {
	while (isspace((unsigned char)*s)) s++;
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
	return s;
}

/* Calls fn(key, value) for every "key = value" line. */
bool themefile_read_kv(const char *path, void (*fn)(void *, const char *, const char *),
		void *data) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		char *l = trim(line);
		if (*l == '#' || *l == 0) continue;
		char *eq = strchr(l, '=');
		if (!eq) continue;
		*eq = 0;
		fn(data, trim(l), trim(eq + 1));
	}
	fclose(f);
	return true;
}

static bool parse_color(const char *v, uint32_t *out) {
	if (*v != '#') return false;
	size_t n = strlen(v + 1);
	char *end;
	unsigned long c = strtoul(v + 1, &end, 16);
	if (*end) return false;
	if (n == 6) *out = 0xff000000u | (uint32_t)c;
	else if (n == 8) *out = (uint32_t)c;
	else return false;
	return true;
}

static void theme_kv(void *data, const char *k, const char *v) {
	struct xde_theme *t = data;
	struct { const char *k; uint32_t *p; } map[] = {
		{"title_active", &t->title_active}, {"title_inactive", &t->title_inactive},
		{"fg_active", &t->fg_active}, {"fg_inactive", &t->fg_inactive},
		{"border_active", &t->border_active}, {"border_inactive", &t->border_inactive},
		{"btn_hover", &t->btn_hover}, {"btn_press", &t->btn_press},
		{"close_hover", &t->close_hover}, {"close_press", &t->close_press},
		{"close_fg", &t->close_fg}, {"desktop", &t->desktop}, {"accent", &t->accent}, {"link", &t->link},
		{"bar_bg", &t->bar_bg}, {"bar_fg", &t->bar_fg}, {"bar_fg2", &t->bar_fg2},
		{"bar_hover", &t->bar_hover}, {"bar_press", &t->bar_press},
		{"bar_border", &t->bar_border}, {"indicator", &t->indicator},
		{"menu_bg", &t->menu_bg}, {"menu_border", &t->menu_border},
		{"menu_field", &t->menu_field}, {"menu_field_border", &t->menu_field_border},
		{"menu_sel", &t->menu_sel}, {"sel_bg", &t->sel_bg},
		{"btn_bg", &t->btn_bg}, {"btn_border", &t->btn_border},
	};
	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
		if (strcmp(k, map[i].k) == 0) {
			parse_color(v, map[i].p);
		}
	}
}

struct conf_get { const char *key; char *out; int len; };

static void conf_kv(void *data, const char *k, const char *v) {
	struct conf_get *g = data;
	if (strcmp(k, g->key) == 0) {
		snprintf(g->out, g->len, "%s", v);
	}
}

void themefile_conf_get(const char *conf, const char *key, char *out, int outlen,
		const char *def) {
	snprintf(out, outlen, "%s", def);
	struct conf_get g = { key, out, outlen };
	themefile_read_kv(conf, conf_kv, &g);
}

void themefile_paths(char *dir, int dirlen, char *conf, int conflen) {
	const char *xdg = getenv("XDG_CONFIG_HOME");
	const char *home = getenv("HOME");
	if (xdg && *xdg) snprintf(dir, dirlen, "%s/xplora-de", xdg);
	else snprintf(dir, dirlen, "%s/.config/xplora-de", home ? home : "/tmp");
	snprintf(conf, conflen, "%s/xde.conf", dir);
}

bool themefile_load_name(struct xde_theme *out, const char *datadir, const char *name) {
	struct xde_theme t = fallback;
	char path[512];
	snprintf(path, sizeof(path), "%s/themes/%s.theme", datadir, name);
	bool ok = themefile_read_kv(path, theme_kv, &t);
	if (ok) snprintf(t.name, sizeof(t.name), "%s", name);
	*out = t;
	return ok;
}

void themefile_load(struct xde_theme *out, const char *conf, const char *datadir) {
	char name[64];
	themefile_conf_get(conf, "theme", name, sizeof(name), "dark");
	/* names up to 0.7.1 */
	if (!strcmp(name, "win11-light")) snprintf(name, sizeof(name), "white");
	if (!strcmp(name, "win11-dark")) snprintf(name, sizeof(name), "dark");
	for (char *p = name; *p; p++) {
		if (*p == '/') *p = '_'; /* names only, no paths */
	}
	struct xde_theme t = fallback;
	char path[512];
	snprintf(path, sizeof(path), "%s/themes/%s.theme", datadir, name);
	if (themefile_read_kv(path, theme_kv, &t)) {
		snprintf(t.name, sizeof(t.name), "%s", name);
	} else {
		fprintf(stderr, "xde: theme %s not found, using %s\n", path, fallback.name);
	}
	*out = t;
}


/* Sets "key = value" in conf, keeping every other line (comments too).
 * Written to a temp file and renamed: watchers see one IN_MOVED_TO. */
bool themefile_conf_set(const char *conf, const char *key, const char *value) {
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.new", conf);
	FILE *in = fopen(conf, "r"), *out = fopen(tmp, "w");
	if (!out) { if (in) fclose(in); return false; }
	bool done = false;
	char line[1024];
	size_t kl = strlen(key);
	while (in && fgets(line, sizeof(line), in)) {
		const char *p = line;
		while (*p == ' ' || *p == '\t') p++;
		if (!strncmp(p, key, kl) && (p[kl] == ' ' || p[kl] == '\t' || p[kl] == '=')) {
			if (!done) fprintf(out, "%s = %s\n", key, value);
			done = true;
			continue;
		}
		fputs(line, out);
	}
	if (!done) fprintf(out, "%s = %s\n", key, value);
	if (in) fclose(in);
	bool ok = fclose(out) == 0;
	return ok && rename(tmp, conf) == 0;
}
