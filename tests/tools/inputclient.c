#define _GNU_SOURCE
/* Test client for pointer features. Prints one line per event on stdout.
 * usage: xde-inputclient MODE TITLE [HINTX HINTY]
 *   dragsrc  button press starts a drag offering text/plain "hello drag", 48x48 red icon
 *   dragdst  accepts text/plain, prints what was dropped
 *   lock     locks the pointer (SIGUSR1 unlocks with the cursor hint, SIGUSR2 locks again)
 *   confine  confines the pointer to the whole surface
 *   once     like lock, oneshot lifetime
 *   inhibit  keeps the screen on (idle-inhibit), like a video player
 *   plain    only prints pointer events */
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"
#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "relative-pointer-unstable-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"

static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct xdg_wm_base *wm;
static struct wl_data_device_manager *ddm;
static struct wl_data_device *dd;
static struct zwp_pointer_constraints_v1 *pc;
static struct zwp_relative_pointer_manager_v1 *rpm;
static struct zwp_locked_pointer_v1 *locked;
static struct zwp_idle_inhibit_manager_v1 *iim;
static struct wl_surface *surf, *icon;
static struct wl_pointer *ptr;
static struct wl_data_offer *offer;
static const char *mode;
static bool mapped;
static double hx = -1, hy = -1;
#define SAY(...) do { printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)

static void reg_global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
	if (!strcmp(i, "wl_compositor")) comp = wl_registry_bind(r, n, &wl_compositor_interface, 4);
	else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r, n, &wl_shm_interface, 1);
	else if (!strcmp(i, "wl_seat")) seat = wl_registry_bind(r, n, &wl_seat_interface, 5);
	else if (!strcmp(i, "xdg_wm_base")) wm = wl_registry_bind(r, n, &xdg_wm_base_interface, 1);
	else if (!strcmp(i, "wl_data_device_manager")) ddm = wl_registry_bind(r, n, &wl_data_device_manager_interface, 3);
	else if (!strcmp(i, "zwp_pointer_constraints_v1")) pc = wl_registry_bind(r, n, &zwp_pointer_constraints_v1_interface, 1);
	else if (!strcmp(i, "zwp_idle_inhibit_manager_v1")) iim = wl_registry_bind(r, n, &zwp_idle_inhibit_manager_v1_interface, 1);
	else if (!strcmp(i, "zwp_relative_pointer_manager_v1")) rpm = wl_registry_bind(r, n, &zwp_relative_pointer_manager_v1_interface, 1);
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener reg_l = { reg_global, reg_remove };
static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t s) { xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wm_l = { wm_ping };

static struct wl_buffer *solid(int w, int h, uint32_t c) {
	size_t sz = (size_t)w * h * 4;
	int fd = memfd_create("t", 0);
	if (ftruncate(fd, sz) < 0) exit(1);
	uint32_t *px = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	for (int i = 0; i < w * h; i++) px[i] = c;
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, sz);
	struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return b;
}

/* ---- drag source ---- */
static void src_target(void *d, struct wl_data_source *s, const char *m) { SAY("target %s", m ? m : "-"); }
static void src_send(void *d, struct wl_data_source *s, const char *m, int32_t fd) {
	(void)!write(fd, "hello drag", 10);
	close(fd);
	SAY("send %s", m);
}
static void src_cancelled(void *d, struct wl_data_source *s) { SAY("cancelled"); wl_data_source_destroy(s); }
static void src_drop(void *d, struct wl_data_source *s) { SAY("drop_performed"); }
static void src_finished(void *d, struct wl_data_source *s) { SAY("finished"); wl_data_source_destroy(s); }
static void src_action(void *d, struct wl_data_source *s, uint32_t a) { SAY("action %u", a); }
static const struct wl_data_source_listener src_l = { src_target, src_send, src_cancelled, src_drop, src_finished, src_action };

static void start_drag(uint32_t serial) {
	struct wl_data_source *s = wl_data_device_manager_create_data_source(ddm);
	wl_data_source_add_listener(s, &src_l, NULL);
	wl_data_source_offer(s, "text/plain");
	wl_data_source_set_actions(s, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
	icon = wl_compositor_create_surface(comp);
	wl_data_device_start_drag(dd, s, surf, icon, serial);
	wl_surface_attach(icon, solid(48, 48, 0xffff0000), 0, 0);
	wl_surface_damage_buffer(icon, 0, 0, 48, 48);
	wl_surface_commit(icon);
	SAY("drag started");
}

/* ---- drag target ---- */
static void off_offer(void *d, struct wl_data_offer *o, const char *m) { SAY("offer %s", m); }
static void off_src(void *d, struct wl_data_offer *o, uint32_t a) {}
static void off_action(void *d, struct wl_data_offer *o, uint32_t a) {}
static const struct wl_data_offer_listener off_l = { off_offer, off_src, off_action };
static void dd_offer(void *d, struct wl_data_device *x, struct wl_data_offer *o) { wl_data_offer_add_listener(o, &off_l, NULL); }
static void dd_enter(void *d, struct wl_data_device *x, uint32_t serial, struct wl_surface *s,
		wl_fixed_t sx, wl_fixed_t sy, struct wl_data_offer *o) {
	SAY("dnd-enter %.0f %.0f", wl_fixed_to_double(sx), wl_fixed_to_double(sy));
	offer = o;
	if (o && !strcmp(mode, "dragdst")) {
		wl_data_offer_accept(o, serial, "text/plain");
		wl_data_offer_set_actions(o, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
	}
}
static void dd_leave(void *d, struct wl_data_device *x) { SAY("dnd-leave"); offer = NULL; }
static void dd_motion(void *d, struct wl_data_device *x, uint32_t t, wl_fixed_t sx, wl_fixed_t sy) {
	SAY("dnd-motion %.0f %.0f", wl_fixed_to_double(sx), wl_fixed_to_double(sy));
}
static void dd_drop(void *d, struct wl_data_device *x) {
	int p[2];
	if (!offer || pipe(p)) return;
	wl_data_offer_receive(offer, "text/plain", p[1]);
	close(p[1]);
	wl_display_flush(dpy);
	char b[64] = {0};
	ssize_t n = read(p[0], b, sizeof(b) - 1); /* another process answers */
	close(p[0]);
	SAY("dropped %.*s", (int)(n > 0 ? n : 0), b);
	wl_data_offer_finish(offer);
	wl_data_offer_destroy(offer);
	offer = NULL;
}
static void dd_selection(void *d, struct wl_data_device *x, struct wl_data_offer *o) {}
static const struct wl_data_device_listener dd_l = { dd_offer, dd_enter, dd_leave, dd_motion, dd_drop, dd_selection };

/* ---- pointer ---- */
static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f, wl_fixed_t x, wl_fixed_t y) {
	SAY("enter %.0f %.0f", wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *f) { SAY("leave"); }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
	SAY("motion %.0f %.0f", wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
	SAY("button %u %u", b, st);
	if (st && !strcmp(mode, "dragsrc")) start_drag(s);
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_src(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {}
static void p_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener p_l = { p_enter, p_leave, p_motion, p_button, p_axis, p_frame, p_src, p_stop, p_disc };

static void rel_motion(void *d, struct zwp_relative_pointer_v1 *r, uint32_t hi, uint32_t lo,
		wl_fixed_t dx, wl_fixed_t dy, wl_fixed_t ux, wl_fixed_t uy) {
	SAY("rel %.1f %.1f %.1f %.1f", wl_fixed_to_double(dx), wl_fixed_to_double(dy),
		wl_fixed_to_double(ux), wl_fixed_to_double(uy));
}
static const struct zwp_relative_pointer_v1_listener rel_l = { rel_motion };
static void lk_on(void *d, struct zwp_locked_pointer_v1 *l) { SAY("locked"); }
static void lk_off(void *d, struct zwp_locked_pointer_v1 *l) { SAY("unlocked"); }
static const struct zwp_locked_pointer_v1_listener lk_l = { lk_on, lk_off };
static void cf_on(void *d, struct zwp_confined_pointer_v1 *l) { SAY("confined"); }
static void cf_off(void *d, struct zwp_confined_pointer_v1 *l) { SAY("unconfined"); }
static const struct zwp_confined_pointer_v1_listener cf_l = { cf_on, cf_off };

static void lock_pointer(uint32_t life) {
	locked = zwp_pointer_constraints_v1_lock_pointer(pc, surf, ptr, NULL, life);
	zwp_locked_pointer_v1_add_listener(locked, &lk_l, NULL);
	if (hx >= 0) {
		zwp_locked_pointer_v1_set_cursor_position_hint(locked, wl_fixed_from_double(hx), wl_fixed_from_double(hy));
		wl_surface_commit(surf);
	}
}

static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
	xdg_surface_ack_configure(xs, serial);
	if (!mapped) {
		wl_surface_attach(surf, solid(300, 200, !strcmp(mode, "dragdst") ? 0xff2040c0 : 0xff209040), 0, 0);
		wl_surface_damage_buffer(surf, 0, 0, 300, 200);
		mapped = true;
	}
	wl_surface_commit(surf);
}
static const struct xdg_surface_listener xs_l = { xs_configure };
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *st) {}
static void tl_close(void *d, struct xdg_toplevel *t) { exit(0); }
static const struct xdg_toplevel_listener tl_l = { .configure = tl_configure, .close = tl_close };

int main(int argc, char **argv) {
	if (argc < 3) return 1;
	mode = argv[1];
	if (argc > 4) { hx = atof(argv[3]); hy = atof(argv[4]); }
	dpy = wl_display_connect(NULL);
	if (!dpy) return 1;
	struct wl_registry *reg = wl_display_get_registry(dpy);
	wl_registry_add_listener(reg, &reg_l, NULL);
	wl_display_roundtrip(dpy);
	xdg_wm_base_add_listener(wm, &wm_l, NULL);
	ptr = wl_seat_get_pointer(seat);
	wl_pointer_add_listener(ptr, &p_l, NULL);
	dd = wl_data_device_manager_get_data_device(ddm, seat);
	wl_data_device_add_listener(dd, &dd_l, NULL);
	surf = wl_compositor_create_surface(comp);
	struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm, surf);
	xdg_surface_add_listener(xs, &xs_l, NULL);
	struct xdg_toplevel *tl = xdg_surface_get_toplevel(xs);
	xdg_toplevel_add_listener(tl, &tl_l, NULL);
	xdg_toplevel_set_title(tl, argv[2]);
	xdg_toplevel_set_app_id(tl, "xde-inputclient");
	wl_surface_commit(surf);
	if (!strcmp(mode, "inhibit")) {
		if (iim) zwp_idle_inhibit_manager_v1_create_inhibitor(iim, surf);
		else SAY("missing protocol");
	}
	bool lock = !strcmp(mode, "lock") || !strcmp(mode, "once"), conf = !strcmp(mode, "confine");
	if (lock || conf) {
		if (!pc || !rpm) { SAY("missing protocol"); lock = conf = false; }
		else {
			zwp_relative_pointer_v1_add_listener(
				zwp_relative_pointer_manager_v1_get_relative_pointer(rpm, ptr), &rel_l, NULL);
			if (conf) zwp_confined_pointer_v1_add_listener(zwp_pointer_constraints_v1_confine_pointer(pc, surf,
				ptr, NULL, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT), &cf_l, NULL);
			else lock_pointer(!strcmp(mode, "once") ? ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT
				: ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
		}
	}
	sigset_t ss;
	sigemptyset(&ss); sigaddset(&ss, SIGUSR1); sigaddset(&ss, SIGUSR2);
	sigprocmask(SIG_BLOCK, &ss, NULL);
	struct pollfd pf[2] = { { wl_display_get_fd(dpy), POLLIN, 0 }, { signalfd(-1, &ss, SFD_CLOEXEC), POLLIN, 0 } };
	for (;;) {
		wl_display_flush(dpy);
		if (wl_display_dispatch_pending(dpy) < 0) return 0;
		wl_display_flush(dpy);
		if (poll(pf, 2, -1) < 0) return 1;
		if (pf[1].revents) {
			struct signalfd_siginfo si;
			(void)!read(pf[1].fd, &si, sizeof(si));
			if (si.ssi_signo == SIGUSR1 && locked) { zwp_locked_pointer_v1_destroy(locked); locked = NULL; SAY("released"); }
			else if (si.ssi_signo == SIGUSR2 && !locked && pc) lock_pointer(ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
		}
		if (pf[0].revents && wl_display_dispatch(dpy) < 0) return 0;
	}
}
