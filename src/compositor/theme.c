/* Themes: plain text key = #color files in <datadir>/themes/NAME.theme,
 * chosen by "theme = NAME" in $XDG_CONFIG_HOME/xplora-de/xde.conf.
 * The config directory is watched with inotify, so a change applies live. */
#include "xde.h"
#include <ctype.h>
#include <sys/inotify.h>

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif

static const struct xde_theme fallback = {
	.name = "win11-light",
	.title_active = 0xffeef2f7, .title_inactive = 0xfff9f9f9,
	.fg_active = 0xff1b1b1b, .fg_inactive = 0xff8a8a8a,
	.border_active = 0xffc8c8c8, .border_inactive = 0xffe5e5e5,
	.btn_hover = 0x10000000, .btn_press = 0x1c000000,
	.close_hover = 0xffc42b1c, .close_press = 0xffc74f44, .close_fg = 0xffffffff,
	.desktop = 0xffdbe6f2, .accent = 0xff005fb8,
};

static char *trim(char *s) {
	while (isspace((unsigned char)*s)) s++;
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
	return s;
}

/* Calls fn(key, value) for every "key = value" line. */
static bool read_kv(const char *path, void (*fn)(void *, const char *, const char *),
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
		{"close_fg", &t->close_fg}, {"desktop", &t->desktop}, {"accent", &t->accent},
	};
	for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
		if (strcmp(k, map[i].k) == 0) {
			parse_color(v, map[i].p);
		}
	}
}

static void conf_kv(void *data, const char *k, const char *v) {
	if (strcmp(k, "theme") == 0) {
		snprintf(data, 64, "%s", v);
	}
}

static const char *datadir(void) {
	const char *d = getenv("XDE_DATA_DIR");
	return d ? d : XDE_DATADIR;
}

void theme_load(struct xde_server *server) {
	char name[64] = "win11-light";
	read_kv(server->config_path, conf_kv, name);
	for (char *p = name; *p; p++) {
		if (*p == '/') *p = '_'; /* names only, no paths */
	}
	struct xde_theme t = fallback;
	char path[512];
	snprintf(path, sizeof(path), "%s/themes/%s.theme", datadir(), name);
	if (read_kv(path, theme_kv, &t)) {
		snprintf(t.name, sizeof(t.name), "%s", name);
	} else {
		wlr_log(WLR_ERROR, "xde: theme %s not found, using %s", path, fallback.name);
	}
	server->theme = t;
	if (server->bg) {
		uint32_t c = t.desktop;
		float col[4] = { ((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f,
			(c & 0xff) / 255.0f, 1 };
		wlr_scene_rect_set_color(server->bg, col);
	}
	struct xde_toplevel *tl;
	wl_list_for_each(tl, &server->all_toplevels, all_link) {
		tl->title_w = -1; /* force redraw */
		deco_update(tl);
	}
}

static int inotify_ready(int fd, uint32_t mask, void *data) {
	struct xde_server *server = data;
	char buf[4096];
	bool hit = false;
	ssize_t n;
	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		for (char *p = buf; p < buf + n;) {
			struct inotify_event *ev = (struct inotify_event *)p;
			if (ev->len && strcmp(ev->name, "xde.conf") == 0) hit = true;
			p += sizeof(*ev) + ev->len;
		}
	}
	if (hit) theme_load(server);
	return 0;
}

void theme_watch(struct xde_server *server) {
	const char *xdg = getenv("XDG_CONFIG_HOME");
	const char *home = getenv("HOME");
	char dir[400];
	if (xdg && *xdg) snprintf(dir, sizeof(dir), "%s/xplora-de", xdg);
	else snprintf(dir, sizeof(dir), "%s/.config/xplora-de", home ? home : "/tmp");
	snprintf(server->config_path, sizeof(server->config_path), "%s/xde.conf", dir);
	mkdir(dir, 0755);
	server->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (server->inotify_fd >= 0 && inotify_add_watch(server->inotify_fd, dir,
			IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) >= 0) {
		wl_event_loop_add_fd(wl_display_get_event_loop(server->wl_display),
			server->inotify_fd, WL_EVENT_READABLE, inotify_ready, server);
	}
	theme_load(server);
}
