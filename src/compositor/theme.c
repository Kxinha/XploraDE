/* Compositor side of themes: load, apply to every window, watch xde.conf. */
#include "xde.h"
#include <sys/inotify.h>

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif

static const char *datadir(void) {
	const char *d = getenv("XDE_DATA_DIR");
	return d ? d : XDE_DATADIR;
}

void theme_load(struct xde_server *server) {
	themefile_load(&server->theme, server->config_path, datadir());
	struct xde_theme t = server->theme;
	if (server->bg) {
		uint32_t c = t.desktop;
		float col[4] = { ((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f,
			(c & 0xff) / 255.0f, 1 };
		wlr_scene_rect_set_color(server->bg, col);
	}
	wallpaper_update(server, true);
	if (server->tearing_mgr) game_config(server);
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
	if (hit) {
		theme_load(server);
		xde_input_load(server);
		ws_config(server);
		idle_config(server);
		color_config(server);
	}
	return 0;
}

void theme_watch(struct xde_server *server) {
	char dir[400];
	themefile_paths(dir, sizeof(dir), server->config_path, sizeof(server->config_path));
	mkdir(dir, 0755);
	server->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (server->inotify_fd >= 0 && inotify_add_watch(server->inotify_fd, dir,
			IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE) >= 0) {
		wl_event_loop_add_fd(wl_display_get_event_loop(server->wl_display),
			server->inotify_fd, WL_EVENT_READABLE, inotify_ready, server);
	}
	theme_load(server);
	xde_input_load(server);
}
