#define _GNU_SOURCE
/* Test client that behaves like a game: xdg_toplevel, asks for fullscreen
 * (before mapping, like SDL), optional wp_tearing_control_v1 async hint, and
 * redraws every frame callback with a moving bar so the output always has
 * damage.
 * usage: xde-gameclient [--vsync] [--windowed] [--title T] [--seconds N] */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"

static struct zxdg_decoration_manager_v1 *deco;
#include "tearing-control-v1-client-protocol.h"

static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wp_tearing_control_manager_v1 *tmgr;
static struct wl_surface *surf;
static int W = 640, H = 480, pending_w, pending_h, frame_no;
static bool configured, running = true, fullscreen_state;
static struct wl_buffer *buf;
static uint32_t *px;
static int bw, bh;

static void reg_global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
	if (!strcmp(i, wl_compositor_interface.name)) comp = wl_registry_bind(r, n, &wl_compositor_interface, 4);
	else if (!strcmp(i, wl_shm_interface.name)) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
	else if (!strcmp(i, xdg_wm_base_interface.name)) wm = wl_registry_bind(r, n, &xdg_wm_base_interface, 1);
	else if (!strcmp(i, zxdg_decoration_manager_v1_interface.name))
		deco = wl_registry_bind(r, n, &zxdg_decoration_manager_v1_interface, 1);
	else if (!strcmp(i, wp_tearing_control_manager_v1_interface.name))
		tmgr = wl_registry_bind(r, n, &wp_tearing_control_manager_v1_interface, 1);
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = { reg_global, reg_remove };
static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t s) { xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wm_l = { wm_ping };

static void make_buffer(void) {
	if (buf && bw == W && bh == H) return;
	if (buf) { wl_buffer_destroy(buf); munmap(px, (size_t)bw * bh * 4); }
	bw = W; bh = H;
	size_t sz = (size_t)W * H * 4;
	int fd = memfd_create("game", 0);
	if (ftruncate(fd, sz) < 0) exit(1);
	px = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, sz);
	buf = wl_shm_pool_create_buffer(pool, 0, W, H, W * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
}

static void draw(void);
static void frame_done(void *d, struct wl_callback *cb, uint32_t t) { wl_callback_destroy(cb); draw(); }
static const struct wl_callback_listener frame_l = { frame_done };

static void draw(void) {
	make_buffer();
	/* dark green field (game look), a white bar sweeping across */
	for (int i = 0; i < W * H; i++) px[i] = 0xff10602a;
	int x0 = (frame_no * 8) % (W > 40 ? W - 40 : 1);
	for (int y = 0; y < H; y++) for (int x = x0; x < x0 + 40 && x < W; x++) px[y * W + x] = 0xffffffff;
	frame_no++;
	wl_surface_attach(surf, buf, 0, 0);
	wl_surface_damage_buffer(surf, 0, 0, W, H);
	wl_callback_add_listener(wl_surface_frame(surf), &frame_l, NULL);
	wl_surface_commit(surf);
}

static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
	xdg_surface_ack_configure(xs, serial);
	if (pending_w > 0) W = pending_w;
	if (pending_h > 0) H = pending_h;
	bool first = !configured;
	configured = true;
	if (first) draw();
}
static const struct xdg_surface_listener xs_l = { xs_configure };
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) {
	pending_w = w; pending_h = h;
	fullscreen_state = false;
	uint32_t *s;
	wl_array_for_each(s, st) if (*s == XDG_TOPLEVEL_STATE_FULLSCREEN) fullscreen_state = true;
	fprintf(stderr, "configure %dx%d fullscreen=%d\n", w, h, fullscreen_state);
}
static void tl_close(void *d, struct xdg_toplevel *t) { running = false; }
static void tl_bounds(void *d, struct xdg_toplevel *t, int32_t w, int32_t h) {}
static void tl_caps(void *d, struct xdg_toplevel *t, struct wl_array *c) {}
static const struct xdg_toplevel_listener tl_l = { tl_configure, tl_close, tl_bounds, tl_caps };

int main(int argc, char **argv) {
	bool vsync = false, windowed = false;
	const char *title = "Game";
	int seconds = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--vsync")) vsync = true;
		else if (!strcmp(argv[i], "--windowed")) windowed = true;
		else if (!strcmp(argv[i], "--title") && i + 1 < argc) title = argv[++i];
		else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atoi(argv[++i]);
	}
	struct wl_display *dpy = wl_display_connect(NULL);
	if (!dpy) return 1;
	struct wl_registry *reg = wl_display_get_registry(dpy);
	wl_registry_add_listener(reg, &reg_l, NULL);
	wl_display_roundtrip(dpy);
	if (!comp || !shm || !wm) return 1;
	xdg_wm_base_add_listener(wm, &wm_l, NULL);
	surf = wl_compositor_create_surface(comp);
	if (!vsync) {
		if (!tmgr) { fprintf(stderr, "no tearing manager\n"); return 2; }
		struct wp_tearing_control_v1 *tc = wp_tearing_control_manager_v1_get_tearing_control(tmgr, surf);
		wp_tearing_control_v1_set_presentation_hint(tc, WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC);
	}
	struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
	xdg_surface_add_listener(xs, &xs_l, NULL);
	struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
	xdg_toplevel_add_listener(tl, &tl_l, NULL);
	xdg_toplevel_set_title(tl, title);
	xdg_toplevel_set_app_id(tl, "xde-gameclient");
	if (deco && getenv("TEST_CSD")) {
		struct zxdg_toplevel_decoration_v1 *dec =
			zxdg_decoration_manager_v1_get_toplevel_decoration(deco, tl);
		zxdg_toplevel_decoration_v1_set_mode(dec, ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
		xdg_surface_set_window_geometry(xs, 16, 10, W - 32, H - 26);
	}
	if (!windowed) xdg_toplevel_set_fullscreen(tl, NULL);
	wl_surface_commit(surf);
	time_t end = seconds ? time(NULL) + seconds : 0;
	while (running && wl_display_dispatch(dpy) != -1)
		if (end && time(NULL) >= end) break;
	return 0;
}
