/* xde-lock: Xplora DE lock screen, Windows 11 style.
 * ext-session-lock-v1 client: one lock surface per screen, big clock and
 * date first; any key or click shows the sign in card (avatar, name,
 * password box); the password is checked with PAM (service "xde-lock").
 * Security lives in the compositor: if this program dies, the session stays
 * locked and the compositor starts it again. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pwd.h>
#include <security/pam_appl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "ext-session-lock-v1-client-protocol.h"
#include "../common/paint.h"
#include "../common/themefile.h"

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif
#define MAXOUT 8
#define PWMAX 256

struct out {
	struct wl_output *wl;
	uint32_t name;
	struct wl_surface *surf;
	struct ext_session_lock_surface_v1 *ls;
	int w, h;
	struct wl_buffer *buf;
	void *px;
	size_t size;
};

static struct {
	struct wl_display *dpy;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_keyboard *kbd;
	struct wl_pointer *ptr;
	struct ext_session_lock_manager_v1 *mgr;
	struct ext_session_lock_v1 *lock;
	struct out outs[MAXOUT];
	int nout;
	bool locked, done;
	struct xkb_context *xkb;
	struct xkb_keymap *km;
	struct xkb_state *xs;
	/* ui */
	bool signin;      /* sign in card instead of the big clock */
	bool checking, wrong;
	char pw[PWMAX];
	int pwlen;
	char user[64], display[128];
	struct xde_theme theme;
	struct fcft_font *f_clock, *f_date, *f_name, *f_txt;
	int tfd;
} L;

/* ---------- PAM ---------- */
static int conv(int n, const struct pam_message **msg, struct pam_response **resp, void *data) {
	struct pam_response *r = calloc(n, sizeof(*r));
	if (!r) return PAM_BUF_ERR;
	for (int i = 0; i < n; i++) {
		if (msg[i]->msg_style == PAM_PROMPT_ECHO_OFF || msg[i]->msg_style == PAM_PROMPT_ECHO_ON)
			r[i].resp = strdup(L.pw);
	}
	*resp = r;
	return PAM_SUCCESS;
}

static bool check_password(void) {
	const char *service = getenv("XDE_LOCK_PAM");
	struct pam_conv c = { conv, NULL };
	pam_handle_t *h = NULL;
	if (pam_start(service && *service ? service : "xde-lock", L.user, &c, &h) != PAM_SUCCESS) return false;
	int rc = pam_authenticate(h, 0);
	if (rc == PAM_SUCCESS) rc = pam_acct_mgmt(h, 0);
	if (rc == PAM_SUCCESS) pam_setcred(h, PAM_REFRESH_CRED);
	else fprintf(stderr, "xde-lock: authentication failed (%d bytes): %s\n", L.pwlen, pam_strerror(h, rc));
	pam_end(h, rc);
	return rc == PAM_SUCCESS;
}

/* ---------- drawing ---------- */
static void text_c(struct canvas *c, struct fcft_font *f, const char *s, int cx, int base, uint32_t col) {
	int w = paint_text_width(f, s);
	paint_text(c, f, s, cx - w / 2, base, c->w, col);
}

static void draw(struct out *o) {
	if (!o->ls || !o->w) return;
	int w = o->w, h = o->h, stride = w * 4;
	size_t size = (size_t)stride * h;
	if (!o->buf || size != o->size) {
		if (o->buf) { wl_buffer_destroy(o->buf); munmap(o->px, o->size); }
		int fd = memfd_create("xde-lock", MFD_CLOEXEC);
		if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); o->buf = NULL; return; }
		o->px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		struct wl_shm_pool *pool = wl_shm_create_pool(L.shm, fd, size);
		o->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
		wl_shm_pool_destroy(pool);
		close(fd);
		o->size = size;
	}
	struct canvas c = { o->px, w, h };
	struct xde_theme *t = &L.theme;
	/* background: deep vertical gradient from the accent, like the Win11 bloom */
	uint32_t a = t->accent;
	float ar = ((a >> 16) & 0xff) / 255.0f, ag = ((a >> 8) & 0xff) / 255.0f, ab = (a & 0xff) / 255.0f;
	for (int y = 0; y < h; y++) {
		float k = 0.30f - 0.24f * y / (float)h;
		uint32_t px = 0xff000000 | (uint32_t)(ar * k * 255 + 6) << 16 |
			(uint32_t)(ag * k * 255 + 8) << 8 | (uint32_t)(ab * k * 255 + 14);
		uint32_t *row = c.px + (size_t)y * w;
		for (int x = 0; x < w; x++) row[x] = px;
	}
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	char hm[16], date[96];
	strftime(hm, sizeof(hm), "%H:%M", &tm);
	static const char *dias[] = { "domingo", "segunda-feira", "terça-feira", "quarta-feira",
		"quinta-feira", "sexta-feira", "sábado" };
	static const char *meses[] = { "janeiro", "fevereiro", "março", "abril", "maio", "junho",
		"julho", "agosto", "setembro", "outubro", "novembro", "dezembro" };
	snprintf(date, sizeof(date), "%s, %d de %s", dias[tm.tm_wday], tm.tm_mday, meses[tm.tm_mon]);
	if (!L.signin) {
		text_c(&c, L.f_clock, hm, w / 2, h / 4 + 64, 0xffffffff);
		text_c(&c, L.f_date, date, w / 2, h / 4 + 112, 0xf0ffffff);
		text_c(&c, L.f_txt, "Pressione qualquer tecla ou clique para entrar", w / 2, h - 56, 0xb0ffffff);
	} else {
		int cy = h / 2 - 40;
		/* avatar: a circle with the user's initial */
		int r = 64;
		for (int y = -r; y <= r; y++)
			for (int x = -r; x <= r; x++) {
				float d = r - sqrtf((float)(x * x + y * y));
				if (d <= -1) continue;
				float cov = d >= 0 ? 1 : 1 + d;
				uint32_t *p = &c.px[(size_t)(cy - 40 + y) * w + w / 2 + x];
				*p = over(premul(0xffd0d4dc, cov), *p);
			}
		char ini[8] = { (char)((L.display[0] >= 'a' && L.display[0] <= 'z') ? L.display[0] - 32 : L.display[0]), 0 };
		text_c(&c, L.f_clock, ini, w / 2, cy - 40 + 32, 0xff3a4250);
		text_c(&c, L.f_name, L.display, w / 2, cy + 64, 0xffffffff);
		/* password box: Win11 field with the accent underline when focused */
		int bw = 300, bh = 36, bx = w / 2 - bw / 2, by = cy + 92;
		paint_rrect(&c, bx - 1, by - 1, bw + 2, bh + 2, 5, premul(0x60ffffff, 1));
		paint_rrect(&c, bx, by, bw, bh, 4, premul(0xe0202430, 1));
		paint_fill(&c, bx + 2, by + bh - 2, bw - 4, 2, premul(a, 1));
		if (L.checking) {
			text_c(&c, L.f_txt, "Verificando…", w / 2, by + 23, 0xd0ffffff);
		} else if (L.pwlen == 0) {
			paint_text(&c, L.f_txt, "Senha", bx + 12, by + 23, bx + bw - 44, 0x90ffffff);
		} else {
			/* one dot per character */
			int n = 0;
			for (int i = 0; i < L.pwlen; i++) if (((unsigned char)L.pw[i] & 0xc0) != 0x80) n++;
			for (int i = 0; i < n && 12 + i * 12 < bw - 48; i++) {
				int dx = bx + 16 + i * 12, dy = by + bh / 2;
				for (int y = -3; y <= 3; y++)
					for (int x = -3; x <= 3; x++)
						if (x * x + y * y <= 10) c.px[(size_t)(dy + y) * w + dx + x] = 0xffffffff;
			}
		}
		/* the arrow button inside the box */
		paint_rrect(&c, bx + bw - 34, by + 4, 30, bh - 8, 4, premul(a, 1));
		paint_line(&c, bx + bw - 26, by + bh / 2.0f, bx + bw - 12, by + bh / 2.0f, 1.6f, 0xffffffff);
		paint_line(&c, bx + bw - 17, by + bh / 2.0f - 5, bx + bw - 12, by + bh / 2.0f, 1.6f, 0xffffffff);
		paint_line(&c, bx + bw - 17, by + bh / 2.0f + 5, bx + bw - 12, by + bh / 2.0f, 1.6f, 0xffffffff);
		if (L.wrong) text_c(&c, L.f_txt, "A senha está incorreta. Tente novamente.", w / 2, by + bh + 30, 0xffffffff);
		/* clock stays small at the bottom left, like Windows */
		paint_text(&c, L.f_date, hm, 40, h - 64, w, 0xe0ffffff);
		paint_text(&c, L.f_txt, date, 40, h - 36, w, 0xc0ffffff);
	}
	wl_surface_attach(o->surf, o->buf, 0, 0);
	wl_surface_damage_buffer(o->surf, 0, 0, w, h);
	wl_surface_commit(o->surf);
}

static void draw_all(void) {
	for (int i = 0; i < L.nout; i++) draw(&L.outs[i]);
}

/* ---------- lock protocol ---------- */
static void ls_configure(void *d, struct ext_session_lock_surface_v1 *s, uint32_t serial, uint32_t w, uint32_t h) {
	struct out *o = d;
	ext_session_lock_surface_v1_ack_configure(s, serial);
	o->w = w; o->h = h;
	draw(o);
}
static const struct ext_session_lock_surface_v1_listener ls_l = { .configure = ls_configure };

static void out_surface(struct out *o) {
	if (!L.lock || o->ls) return;
	o->surf = wl_compositor_create_surface(L.comp);
	o->ls = ext_session_lock_v1_get_lock_surface(L.lock, o->surf, o->wl);
	ext_session_lock_surface_v1_add_listener(o->ls, &ls_l, o);
}

static void lk_locked(void *d, struct ext_session_lock_v1 *l) { L.locked = true; }
static void lk_finished(void *d, struct ext_session_lock_v1 *l) {
	/* the compositor refused (another locker is active) */
	fprintf(stderr, "xde-lock: lock refused, another locker is running\n");
	exit(1);
}
static const struct ext_session_lock_v1_listener lk_l = { .locked = lk_locked, .finished = lk_finished };

/* ---------- input ---------- */
static void submit(void) {
	if (!L.pwlen) return;
	L.checking = true;
	L.wrong = false;
	draw_all();
	wl_display_roundtrip(L.dpy);
	bool ok = check_password();
	explicit_bzero(L.pw, sizeof(L.pw));
	L.pwlen = 0;
	L.checking = false;
	if (ok) {
		ext_session_lock_v1_unlock_and_destroy(L.lock);
		L.lock = NULL;
		wl_display_roundtrip(L.dpy);
		L.done = true;
		return;
	}
	L.wrong = true;
	draw_all();
}

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int fd, uint32_t size) {
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return;
	xkb_keymap_unref(L.km);
	xkb_state_unref(L.xs);
	L.km = xkb_keymap_new_from_string(L.xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	munmap(map, size);
	L.xs = L.km ? xkb_state_new(L.km) : NULL;
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su, struct wl_array *a) {}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su) {}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !L.xs || L.checking) return;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(L.xs, key + 8);
	if (!L.signin) {
		L.signin = true;
		L.wrong = false;
		/* a printable first key already starts the password, like Windows */
		if (sym == XKB_KEY_Return || sym == XKB_KEY_Escape || sym == XKB_KEY_space) { draw_all(); return; }
	}
	if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { submit(); return; }
	if (sym == XKB_KEY_Escape) {
		explicit_bzero(L.pw, sizeof(L.pw));
		L.pwlen = 0;
		L.signin = false;
		L.wrong = false;
	} else if (sym == XKB_KEY_BackSpace) {
		while (L.pwlen > 0 && ((unsigned char)L.pw[--L.pwlen] & 0xc0) == 0x80) {}
		L.pw[L.pwlen] = 0;
	} else {
		char u[8];
		int n = xkb_state_key_get_utf8(L.xs, key + 8, u, sizeof(u));
		if (n > 0 && (unsigned char)u[0] >= 0x20 && L.pwlen + n < PWMAX - 1) {
			memcpy(L.pw + L.pwlen, u, n);
			L.pwlen += n;
			L.pw[L.pwlen] = 0;
		}
		explicit_bzero(u, sizeof(u));
	}
	draw_all();
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
	if (L.xs) xkb_state_update_mask(L.xs, dep, lat, lock, 0, 0, grp);
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t de) {}
static const struct wl_keyboard_listener kbd_l = {
	.keymap = k_keymap, .enter = k_enter, .leave = k_leave, .key = k_key, .modifiers = k_mods, .repeat_info = k_repeat,
};

static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *su, wl_fixed_t x, wl_fixed_t y) {}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *su) {}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
	if (st == WL_POINTER_BUTTON_STATE_PRESSED && !L.signin) { L.signin = true; draw_all(); }
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {}
static void p_frame(void *d, struct wl_pointer *p) {}
static void p_axis_source(void *d, struct wl_pointer *p, uint32_t s) {}
static void p_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) {}
static void p_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) {}
static const struct wl_pointer_listener ptr_l = {
	.enter = p_enter, .leave = p_leave, .motion = p_motion, .button = p_button, .axis = p_axis,
	.frame = p_frame, .axis_source = p_axis_source, .axis_stop = p_axis_stop, .axis_discrete = p_axis_discrete,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !L.kbd) {
		L.kbd = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(L.kbd, &kbd_l, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !L.ptr) {
		L.ptr = wl_seat_get_pointer(s);
		wl_pointer_add_listener(L.ptr, &ptr_l, NULL);
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_l = { .capabilities = seat_caps, .name = seat_name };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
	if (!strcmp(iface, wl_compositor_interface.name)) L.comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name)) L.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, ext_session_lock_manager_v1_interface.name))
		L.mgr = wl_registry_bind(r, name, &ext_session_lock_manager_v1_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !L.seat) {
		L.seat = wl_registry_bind(r, name, &wl_seat_interface, 5);
		wl_seat_add_listener(L.seat, &seat_l, NULL);
	} else if (!strcmp(iface, wl_output_interface.name) && L.nout < MAXOUT) {
		struct out *o = &L.outs[L.nout++];
		memset(o, 0, sizeof(*o));
		o->name = name;
		o->wl = wl_registry_bind(r, name, &wl_output_interface, 1);
		out_surface(o); /* hotplugged while locked gets covered too */
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {
	for (int i = 0; i < L.nout; i++) {
		struct out *o = &L.outs[i];
		if (o->name != name) continue;
		if (o->ls) ext_session_lock_surface_v1_destroy(o->ls);
		if (o->surf) wl_surface_destroy(o->surf);
		if (o->buf) { wl_buffer_destroy(o->buf); munmap(o->px, o->size); }
		wl_output_destroy(o->wl);
		*o = L.outs[--L.nout];
		if (o != &L.outs[L.nout] && o->ls)
			ext_session_lock_surface_v1_set_user_data(o->ls, o);
		return;
	}
}
static const struct wl_registry_listener reg_l = { .global = reg_global, .global_remove = reg_remove };

int main(void) {
	struct passwd *pw = getpwuid(getuid());
	if (!pw) { fprintf(stderr, "xde-lock: who am I?\n"); return 1; }
	snprintf(L.user, sizeof(L.user), "%s", pw->pw_name);
	/* GECOS full name if there is one */
	snprintf(L.display, sizeof(L.display), "%s", pw->pw_gecos && *pw->pw_gecos ? pw->pw_gecos : pw->pw_name);
	char *comma = strchr(L.display, ',');
	if (comma) *comma = 0;
	if (!*L.display) snprintf(L.display, sizeof(L.display), "%s", L.user);

	const char *dd = getenv("XDE_DATA_DIR");
	if (!dd) dd = XDE_DATADIR;
	char confdir[512], conf[600];
	themefile_paths(confdir, sizeof(confdir), conf, sizeof(conf));
	themefile_load(&L.theme, conf, dd);
	fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
	L.f_clock = paint_font(dd, "pixelsize=96:weight=semibold");
	L.f_date = paint_font(dd, "pixelsize=24");
	L.f_name = paint_font(dd, "pixelsize=26:weight=semibold");
	L.f_txt = paint_font(dd, "pixelsize=14");
	L.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);

	L.dpy = wl_display_connect(NULL);
	if (!L.dpy) { fprintf(stderr, "xde-lock: no wayland display\n"); return 1; }
	struct wl_registry *reg = wl_display_get_registry(L.dpy);
	wl_registry_add_listener(reg, &reg_l, NULL);
	wl_display_roundtrip(L.dpy);
	if (!L.mgr || !L.comp || !L.shm) { fprintf(stderr, "xde-lock: compositor has no session lock\n"); return 1; }
	L.lock = ext_session_lock_manager_v1_lock(L.mgr);
	ext_session_lock_v1_add_listener(L.lock, &lk_l, NULL);
	for (int i = 0; i < L.nout; i++) out_surface(&L.outs[i]);
	wl_display_roundtrip(L.dpy);

	/* the clock ticks once a minute, on the minute */
	L.tfd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC);
	struct itimerspec its = { .it_interval = { 60, 0 } };
	its.it_value.tv_sec = (time(NULL) / 60 + 1) * 60;
	timerfd_settime(L.tfd, TFD_TIMER_ABSTIME, &its, NULL);

	while (!L.done) {
		wl_display_flush(L.dpy);
		struct pollfd fds[2] = { { wl_display_get_fd(L.dpy), POLLIN, 0 }, { L.tfd, POLLIN, 0 } };
		if (poll(fds, 2, -1) < 0 && errno != EINTR) break;
		if (fds[0].revents & POLLIN) { if (wl_display_dispatch(L.dpy) < 0) break; }
		else if (fds[0].revents & (POLLERR | POLLHUP)) break;
		if (fds[1].revents & POLLIN) { uint64_t n; (void)!read(L.tfd, &n, sizeof(n)); draw_all(); }
	}
	explicit_bzero(L.pw, sizeof(L.pw));
	wl_display_disconnect(L.dpy);
	return L.done ? 0 : 1;
}
