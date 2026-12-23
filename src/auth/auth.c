/* xde-auth: the "administrator permission" window (the shell's polkit agent
 * starts it, see session.c). It shows who asks for what, takes the password and
 * hands it to polkit's own helper, which is the part that runs PAM as root and
 * tells polkitd. This program has no privileges and never checks anything itself.
 *
 * stdin: "key value" lines: message, action, command, cookie, user (one or more).
 * fd 3: gets 'y' when the helper says SUCCESS; closing without it means cancelled. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "../common/hidpi.h"
#include "../common/paint.h"
#include "../common/themefile.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif
#define W 440
#define PAD 24
#define PWMAX 512
#define MAXUSER 16

enum { H_NONE, H_FIELD, H_OK, H_CANCEL, H_USER, H_EYE };

static struct {
	struct wl_display *dpy;
	struct wl_compositor *comp;
	struct wl_shm *shm;
	struct wl_seat *seat;
	struct wl_keyboard *kbd;
	struct wl_pointer *ptr;
	struct zwlr_layer_shell_v1 *shell;
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct wl_buffer *buf;
	uint32_t *px;
	size_t size;
	bool ready;
	struct xkb_context *xkb;
	struct xkb_keymap *km;
	struct xkb_state *xs;
	struct xde_theme theme;
	struct fcft_font *font, *semi, *title, *small;
	/* request */
	char message[1024], action[256], command[1024], cookie[256];
	char users[MAXUSER][64];
	int nuser, cur;
	/* text of the message, split in lines */
	char line[6][256];
	int nline, h;
	/* helper */
	pid_t pid;
	int in, out;            /* from and to the helper, -1 = not running */
	char rbuf[2048];
	int rlen;
	char prompt[128];       /* what PAM asks ("Password: ") */
	bool asked, echo, answered, checking;
	char note[256];         /* message from PAM or ours */
	bool bad;               /* note is an error */
	char pw[PWMAX];
	int pwlen;
	bool reveal, caret;
	int cfd;                /* caret timer */
	double mx, my;
	int hover, press;
	bool done, ok;
} A = { .in = -1, .out = -1 };

struct box { int x, y, w, h; };
static struct box field_box(void) { return (struct box){ PAD, A.h - 72 - 34 - 44, W - 2 * PAD, 34 }; }
static struct box eye_box(void) { struct box f = field_box(); return (struct box){ f.x + f.w - 34, f.y + 3, 30, 28 }; }
static struct box user_box(void) { struct box f = field_box(); return (struct box){ PAD, f.y - 52, W - 2 * PAD, 40 }; }
static struct box btn_box(int i) { int w = (W - 2 * PAD - 8) / 2; return (struct box){ PAD + i * (w + 8), A.h - 52, w, 32 }; }
static bool in(struct box b) { return A.mx >= b.x && A.my >= b.y && A.mx < b.x + b.w && A.my < b.y + b.h; }

/* ---------- drawing ---------- */

static bool caps_on(void) { return A.xs && xkb_state_mod_name_is_active(A.xs, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0; }

/* cut to width with an ellipsis */
static void text_fit(struct canvas *c, struct fcft_font *f, const char *s, int x, int base, int w, uint32_t col) {
	char b[1100];
	snprintf(b, sizeof(b), "%s", s);
	size_t n = strlen(b);
	if (n > sizeof(b) - 8) b[n = sizeof(b) - 8] = 0;
	while (n && paint_text_width(f, b) > w) {
		n -= n > 3 && !strcmp(b + n - 3, "…") ? 3 : 0;
		do n--; while (n && ((unsigned char)b[n] & 0xc0) == 0x80);
		strcpy(b + n, "…");
		n += 3;
		if (n <= 3) break;
	}
	paint_text(c, f, b, x, base, x + w + 2, col);
}

static void wrap(void) {
	const char *p = A.message;
	A.nline = 0;
	while (*p && A.nline < 6) {
		char l[256] = "";
		int used = 0;
		while (*p) {
			int w = strcspn(p, " ");
			char t[256];
			if (used + w + 2 > (int)sizeof(t)) break;
			snprintf(t, sizeof(t), "%s%s%.*s", l, used ? " " : "", w, p);
			if (used && paint_text_width(A.font, t) > W - 2 * PAD) break;
			used = snprintf(l, sizeof(l), "%s", t);
			p += w;
			while (*p == ' ') p++;
		}
		if (!used) { snprintf(l, sizeof(l), "%.200s", p); p += strlen(l); }
		snprintf(A.line[A.nline++], sizeof(A.line[0]), "%s", l);
	}
	A.h = 76 + A.nline * 20 + (A.command[0] ? 26 : 0) + 52 + 12 + 34 + 44 + 72;
}

static void shield(struct canvas *c, float x, float y, uint32_t col) {
	/* half filled shield, 20 x 22 */
	static const float p[][2] = { { 10, 0 }, { 19, 3.5f }, { 19, 11 }, { 16, 17 }, { 10, 21 }, { 4, 17 }, { 1, 11 }, { 1, 3.5f }, { 10, 0 } };
	for (int i = 0; i < 8; i++) paint_line(c, x + p[i][0], y + p[i][1], x + p[i + 1][0], y + p[i + 1][1], 1.8f, col);
	for (float k = 0; k < 8; k += 0.8f) paint_line(c, x + 10 - k, y + 1.5f + k * 0.4f, x + 10 - k, y + 20 - k * 0.7f, 1.2f, col);
}

static void draw(void) {
	if (!A.ready) return;
	struct canvas c = hidpi_canvas(A.surf, W, A.h);
	size_t size = (size_t)c.pw * c.ph * 4;
	int fd = memfd_create("xde-auth", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); return; }
	c.px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	const struct xde_theme *t = &A.theme;
	int asc = A.font ? A.font->ascent : 11;
	paint_rrect(&c, 0, 0, W, A.h, 10, t->menu_border);
	paint_rrect(&c, 1, 1, W - 2, A.h - 2, 9, t->menu_bg | 0xff000000);
	shield(&c, PAD, 25, t->accent);
	paint_text(&c, A.title, "Administrator permission", PAD + 32, 42, W - PAD, t->bar_fg);
	int y = 76;
	for (int i = 0; i < A.nline; i++, y += 20) paint_text(&c, A.font, A.line[i], PAD, y + asc / 2, W - PAD + 4, t->bar_fg);
	if (A.command[0]) text_fit(&c, A.small, A.command, PAD, y + 10, W - 2 * PAD, t->bar_fg2);
	/* who signs */
	struct box u = user_box();
	if (A.nuser > 1 && A.hover == H_USER) paint_rrect(&c, u.x - 6, u.y, u.w + 12, u.h, 6, t->menu_sel);
	paint_rrect(&c, u.x, u.y + 5, 30, 30, 15, t->accent);
	const char *name = A.users[A.cur];
	char ini[2] = { (char)(name[0] >= 'a' && name[0] <= 'z' ? name[0] - 32 : name[0]), 0 };
	paint_text(&c, A.semi, ini, u.x + 15 - paint_text_width(A.semi, ini) / 2, u.y + 25, W, 0xffffffff);
	paint_text(&c, A.semi, name, u.x + 42, u.y + 25, W - PAD - 90, t->bar_fg);
	if (A.nuser > 1) {
		const char *sw = "Other user";
		paint_text(&c, A.small, sw, u.x + u.w - paint_text_width(A.small, sw), u.y + 24, W, t->bar_fg2);
	}
	/* field */
	struct box f = field_box();
	paint_rrect(&c, f.x, f.y, f.w, f.h, 5, t->menu_field_border);
	paint_rrect(&c, f.x + 1, f.y + 1, f.w - 2, f.h - 2, 4, t->menu_field | 0xff000000);
	paint_fill(&c, f.x + 2, f.y + f.h - 2, f.w - 4, 2, t->accent);
	int base = f.y + f.h / 2 + asc / 2 - 1, x = f.x + 12, maxx = f.x + f.w - 40;
	if (A.checking) paint_text(&c, A.font, "Checking…", x, base, maxx, t->bar_fg2);
	else if (!A.pwlen) {
		char pr[128];
		snprintf(pr, sizeof(pr), "%s", A.prompt[0] ? A.prompt : "Password");
		size_t n = strlen(pr);
		while (n && (pr[n - 1] == ' ' || pr[n - 1] == ':')) pr[--n] = 0;
		paint_text(&c, A.font, pr, x + 3, base, maxx, t->bar_fg2);
	} else if (A.reveal || A.echo) x += paint_text(&c, A.font, A.pw, x, base, maxx, t->bar_fg);
	else {
		int n = 0, fit = (maxx - x) / 11;
		for (int i = 0; i < A.pwlen; i++) n += ((unsigned char)A.pw[i] & 0xc0) != 0x80;
		if (n > fit) n = fit;
		for (int i = 0; i < n; i++) paint_dot(&c, x + 4 + i * 11, f.y + f.h / 2, 3.4f, t->bar_fg);
		x += n * 11 + 1;
	}
	if (A.caret && !A.checking) paint_fill(&c, x < maxx ? x : maxx, f.y + 8, 1, f.h - 16, t->bar_fg);
	if (A.pwlen && !A.checking && !A.echo) {
		struct box e = eye_box();
		if (A.hover == H_EYE || A.reveal) paint_rrect(&c, e.x, e.y, e.w, e.h, 4, t->menu_sel);
		float ex = e.x + e.w / 2.0f, ey = e.y + e.h / 2.0f;
		for (int k = 0; k < 12; k++) {
			float a = -1 + k / 6.0f, b = a + 1 / 6.0f;
			paint_line(&c, ex + a * 8, ey - (1 - a * a) * 5, ex + b * 8, ey - (1 - b * b) * 5, 1.2f, t->bar_fg);
			paint_line(&c, ex + a * 8, ey + (1 - a * a) * 5, ex + b * 8, ey + (1 - b * b) * 5, 1.2f, t->bar_fg);
		}
		paint_dot(&c, ex, ey, 2.2f, t->bar_fg);
	}
	const char *note = A.note[0] ? A.note : caps_on() ? "Caps Lock is on" : NULL;
	if (note) text_fit(&c, A.small, note, f.x, f.y + f.h + 20, f.w, A.note[0] && A.bad ? 0xffe05050 : t->bar_fg2);
	/* buttons, primary first like the other dialogs */
	for (int i = 0; i < 2; i++) {
		struct box q = btn_box(i);
		bool hov = A.hover == (i ? H_CANCEL : H_OK);
		const char *l = i ? "Cancel" : "Allow";
		if (i) paint_rrect(&c, q.x, q.y, q.w, q.h, 5, t->menu_field_border);
		paint_rrect(&c, q.x + i, q.y + i, q.w - 2 * i, q.h - 2 * i, 5 - i,
			i ? (hov ? t->menu_sel : t->menu_field) | 0xff000000 : premul(t->accent, hov ? 0.88f : 1) | 0xff000000);
		uint32_t a = t->accent;
		float lum = 0.2126f * ((a >> 16) & 0xff) + 0.7152f * ((a >> 8) & 0xff) + 0.0722f * (a & 0xff);
		paint_text(&c, A.font, l, q.x + (q.w - paint_text_width(A.font, l)) / 2, q.y + q.h / 2 + asc / 2 - 1, q.x + q.w,
			i ? t->bar_fg : lum > 150 ? 0xff000000 : 0xffffffff);
	}
	munmap(c.px, size);
	struct wl_shm_pool *pool = wl_shm_create_pool(A.shm, fd, size);
	struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, c.pw, c.ph, c.pw * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	hidpi_attach(A.surf, b, W, A.h);
	wl_surface_commit(A.surf);
	if (A.buf) wl_buffer_destroy(A.buf);
	A.buf = b;
}
static void rescale(void *d) { draw(); }

static void caret_arm(void) {
	A.caret = true;
	struct itimerspec it = { { 0, 530000000 }, { 0, 530000000 } };
	timerfd_settime(A.cfd, 0, &it, NULL);
}

/* ---------- the polkit helper ---------- */

static void wipe(void) { explicit_bzero(A.pw, sizeof(A.pw)); A.pwlen = 0; A.reveal = false; }

static void helper_stop(void) {
	if (A.in >= 0) close(A.in);
	if (A.out >= 0 && A.out != A.in) close(A.out);
	A.in = A.out = -1;
	if (A.pid > 0) kill(A.pid, SIGTERM); /* a setuid one ends by itself: its pipe just closed */
	A.pid = 0;
	explicit_bzero(A.rbuf, sizeof(A.rbuf));
	A.rlen = 0;
	A.asked = A.answered = A.checking = false;
}

static bool send_all(const char *s, size_t n) {
	while (n) {
		ssize_t k = write(A.out, s, n);
		if (k < 0 && errno == EINTR) continue;
		if (k <= 0) return false;
		s += k; n -= k;
	}
	return true;
}

/* Recent polkit: a root service behind a socket. Older ones (and as a fallback):
 * a setuid program. The cookie always goes through the pipe, never argv. */
static bool helper_start(void) {
	helper_stop();
	const char *test = getenv("XDE_POLKIT_HELPER"), *user = A.users[A.cur];
	struct sockaddr_un sa = { .sun_family = AF_UNIX, .sun_path = "/run/polkit/agent-helper.socket" };
	if (!test) {
		int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (fd >= 0 && connect(fd, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
			A.in = A.out = fd;
			if (send_all(user, strlen(user)) && send_all("\n", 1) &&
					send_all(A.cookie, strlen(A.cookie)) && send_all("\n", 1)) return true;
			helper_stop();
		} else if (fd >= 0) close(fd);
	}
	static const char *const paths[] = { "/usr/lib/polkit-1/polkit-agent-helper-1", "/usr/libexec/polkit-agent-helper-1",
		"/usr/lib/policykit-1/polkit-agent-helper-1", "/usr/libexec/polkit-1/polkit-agent-helper-1" };
	const char *exe = test;
	for (int i = 0; !exe && i < 4; i++) if (access(paths[i], X_OK) == 0) exe = paths[i];
	int a[2], b[2];
	if (!exe || pipe2(a, O_CLOEXEC)) return false;
	if (pipe2(b, O_CLOEXEC)) { close(a[0]); close(a[1]); return false; }
	A.pid = fork();
	if (A.pid == 0) {
		dup2(a[0], 0);
		dup2(b[1], 1);
		close(3);
		signal(SIGCHLD, SIG_DFL);
		signal(SIGPIPE, SIG_DFL);
		execl(exe, exe, user, (void *)NULL);
		_exit(127);
	}
	close(a[0]);
	close(b[1]);
	A.in = b[0];
	A.out = a[1];
	return A.pid > 0 && send_all(A.cookie, strlen(A.cookie)) && send_all("\n", 1);
}

static void note(const char *s, bool bad) { snprintf(A.note, sizeof(A.note), "%.255s", s); A.bad = bad; }

static void answer(void) {
	if (!A.asked || A.answered) return;
	A.answered = A.checking = true;
	bool ok = send_all(A.pw, A.pwlen) && send_all("\n", 1);
	wipe();
	if (!ok) { helper_stop(); note("The password could not be checked. Try again.", true); }
	draw();
}

static void unescape(char *s) { /* the helper sends g_strescape()d text */
	char *o = s;
	for (; *s; s++) {
		if (*s != '\\' || !s[1]) { *o++ = *s; continue; }
		s++;
		if (*s >= '0' && *s <= '7') {
			int v = 0, k = 0;
			while (k < 3 && *s >= '0' && *s <= '7') { v = v * 8 + *s++ - '0'; k++; }
			s--;
			*o++ = (char)v;
		} else *o++ = *s == 'n' || *s == 't' || *s == 'r' ? ' ' : *s;
	}
	*o = 0;
}

static void helper_line(char *l) {
	unescape(l);
	if (!strncmp(l, "PAM_PROMPT_ECHO_OFF ", 20) || !strncmp(l, "PAM_PROMPT_ECHO_ON ", 19)) {
		A.echo = l[17] == 'N';
		snprintf(A.prompt, sizeof(A.prompt), "%s", l + (A.echo ? 19 : 20));
		A.asked = true;
		A.answered = A.checking = false;
	} else if (!strncmp(l, "PAM_ERROR_MSG ", 14)) note(l + 14, true);
	else if (!strncmp(l, "PAM_TEXT_INFO ", 14)) note(l + 14, false);
	else if (!strncmp(l, "SUCCESS", 7)) A.ok = A.done = true;
	else if (!strncmp(l, "FAILURE", 7)) {
		bool tried = A.answered;
		if (tried && !(A.note[0] && A.bad)) note("The password is incorrect. Try again.", true);
		helper_stop();
		if (tried) helper_start(); /* same cookie, new conversation */
		else if (!A.note[0]) note("Permission could not be checked.", true);
	}
}

static void helper_read(void) {
	ssize_t n = read(A.in, A.rbuf + A.rlen, sizeof(A.rbuf) - 1 - A.rlen);
	if (n <= 0) {
		bool tried = A.answered;
		helper_stop();
		note(tried ? "The password could not be checked. Try again." : "The permission service is not answering.", true);
		draw();
		return;
	}
	A.rlen += n;
	A.rbuf[A.rlen] = 0;
	char *nl;
	while (A.in >= 0 && !A.done && (nl = memchr(A.rbuf, '\n', A.rlen))) {
		char l[sizeof(A.rbuf)];
		int k = nl - A.rbuf;
		memcpy(l, A.rbuf, k);
		l[k] = 0;
		A.rlen -= k + 1;
		memmove(A.rbuf, nl + 1, A.rlen);
		helper_line(l);
	}
	if (A.rlen >= (int)sizeof(A.rbuf) - 1) A.rlen = 0;
	draw();
}

static void submit(void) {
	if (A.checking) return;
	if (A.in < 0) { note("", false); if (!helper_start()) note("polkit is not installed correctly.", true); draw(); return; }
	if (!A.pwlen && !A.echo) return;
	note("", false);
	answer();
}
static void next_user(int d) {
	if (A.nuser < 2 || A.checking) return;
	A.cur = (A.cur + d + A.nuser) % A.nuser;
	wipe();
	note("", false);
	helper_start();
	draw();
}

/* ---------- input ---------- */

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int fd, uint32_t size) {
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED) return;
	xkb_keymap_unref(A.km);
	xkb_state_unref(A.xs);
	A.km = xkb_keymap_new_from_string(A.xkb, map, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
	munmap(map, size);
	A.xs = A.km ? xkb_state_new(A.km) : NULL;
}
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su, struct wl_array *a) {}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su) {}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !A.xs) return;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(A.xs, key + 8);
	if (sym == XKB_KEY_Escape) { A.done = true; return; }
	if (A.checking) return;
	if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { submit(); return; }
	if (sym == XKB_KEY_Up || sym == XKB_KEY_Down) { next_user(sym == XKB_KEY_Up ? -1 : 1); return; }
	if (sym == XKB_KEY_BackSpace) {
		if (xkb_state_mod_name_is_active(A.xs, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0) wipe();
		while (A.pwlen > 0 && ((unsigned char)A.pw[--A.pwlen] & 0xc0) == 0x80) {}
		A.pw[A.pwlen] = 0;
	} else {
		char u[8];
		int n = xkb_state_key_get_utf8(A.xs, key + 8, u, sizeof(u));
		if (n <= 0 || (unsigned char)u[0] < 0x20 || u[0] == 0x7f || A.pwlen + n >= PWMAX - 1) return;
		memcpy(A.pw + A.pwlen, u, n);
		A.pwlen += n;
		A.pw[A.pwlen] = 0;
		explicit_bzero(u, sizeof(u));
	}
	caret_arm();
	draw();
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
	if (!A.xs) return;
	bool caps = caps_on();
	xkb_state_update_mask(A.xs, dep, lat, lock, 0, 0, grp);
	if (caps != caps_on()) draw();
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t de) {}
static const struct wl_keyboard_listener kbd_l = {
	.keymap = k_keymap, .enter = k_enter, .leave = k_leave, .key = k_key, .modifiers = k_mods, .repeat_info = k_repeat,
};

static void hover(void) {
	int h = in(btn_box(0)) ? H_OK : in(btn_box(1)) ? H_CANCEL : A.pwlen && in(eye_box()) ? H_EYE :
		A.nuser > 1 && in(user_box()) ? H_USER : H_NONE;
	if (h != A.hover) { A.hover = h; draw(); }
}
static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *su, wl_fixed_t x, wl_fixed_t y) {
	A.mx = wl_fixed_to_double(x); A.my = wl_fixed_to_double(y);
	hover();
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *su) { A.mx = A.my = -1; hover(); }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
	A.mx = wl_fixed_to_double(x); A.my = wl_fixed_to_double(y);
	hover();
}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
	if (b != BTN_LEFT) return;
	if (st == WL_POINTER_BUTTON_STATE_PRESSED) {
		A.press = A.hover;
		if (A.hover == H_EYE) { A.reveal = true; draw(); }
		return;
	}
	if (A.reveal) { A.reveal = false; draw(); }
	if (A.press != A.hover) return;
	if (A.hover == H_OK) submit();
	else if (A.hover == H_CANCEL) A.done = true;
	else if (A.hover == H_USER) next_user(1);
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
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !A.kbd) {
		A.kbd = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(A.kbd, &kbd_l, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !A.ptr) {
		A.ptr = wl_seat_get_pointer(s);
		wl_pointer_add_listener(A.ptr, &ptr_l, NULL);
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_l = { .capabilities = seat_caps, .name = seat_name };

/* ---------- window ---------- */

static void ls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial, uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(s, serial);
	A.ready = true;
	draw();
}
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *s) { A.done = true; }
static const struct zwlr_layer_surface_v1_listener ls_l = { .configure = ls_configure, .closed = ls_closed };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
	if (hidpi_global(r, name, iface)) return;
	if (!strcmp(iface, wl_compositor_interface.name)) A.comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name)) A.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
		A.shell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !A.seat) {
		A.seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
		wl_seat_add_listener(A.seat, &seat_l, NULL);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener reg_l = { .global = reg_global, .global_remove = reg_remove };

static void read_request(void) {
	char line[2048];
	while (fgets(line, sizeof(line), stdin)) {
		line[strcspn(line, "\n")] = 0;
		char *v = strchr(line, ' ');
		if (!v) continue;
		*v++ = 0;
		if (!strcmp(line, "message")) snprintf(A.message, sizeof(A.message), "%s", v);
		else if (!strcmp(line, "action")) snprintf(A.action, sizeof(A.action), "%s", v);
		else if (!strcmp(line, "command")) snprintf(A.command, sizeof(A.command), "%s", v);
		else if (!strcmp(line, "cookie")) snprintf(A.cookie, sizeof(A.cookie), "%s", v);
		else if (!strcmp(line, "user") && A.nuser < MAXUSER) snprintf(A.users[A.nuser++], sizeof(A.users[0]), "%s", v);
	}
	if (!A.command[0]) snprintf(A.command, sizeof(A.command), "%s", A.action);
}

int main(void) {
	fcntl(3, F_SETFD, FD_CLOEXEC); /* the answer: nobody we start may write it */
	prctl(PR_SET_DUMPABLE, 0);     /* no core dump, no ptrace: a password lives here */
	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_IGN); /* nobody waits for the helper */
	read_request();
	if (!A.cookie[0] || !A.nuser) { fprintf(stderr, "xde-auth: started by the shell only\n"); return 1; }
	const char *dd = getenv("XDE_DATA_DIR");
	if (!dd) dd = XDE_DATADIR;
	char dir[512], conf[600];
	themefile_paths(dir, sizeof(dir), conf, sizeof(conf));
	themefile_load(&A.theme, conf, dd);
	A.font = paint_font(dd, "pixelsize=14");
	A.small = paint_font(dd, "pixelsize=12");
	A.semi = paint_font(dd, "pixelsize=15:weight=semibold");
	A.title = paint_font(dd, "pixelsize=20:weight=semibold");
	A.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	wrap();
	A.dpy = wl_display_connect(NULL);
	if (!A.dpy) return 1;
	wl_registry_add_listener(wl_display_get_registry(A.dpy), &reg_l, NULL);
	wl_display_roundtrip(A.dpy);
	if (!A.comp || !A.shm || !A.shell) return 1;
	A.cfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	A.surf = wl_compositor_create_surface(A.comp);
	hidpi_add(A.surf, rescale, NULL);
	A.ls = zwlr_layer_shell_v1_get_layer_surface(A.shell, A.surf, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "xde-auth");
	zwlr_layer_surface_v1_add_listener(A.ls, &ls_l, NULL);
	zwlr_layer_surface_v1_set_size(A.ls, W, A.h);
	zwlr_layer_surface_v1_set_keyboard_interactivity(A.ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
	wl_surface_commit(A.surf);
	if (!helper_start()) note("polkit is not installed correctly.", true);
	caret_arm();
	while (!A.done) {
		wl_display_flush(A.dpy);
		struct pollfd p[3] = { { wl_display_get_fd(A.dpy), POLLIN, 0 }, { A.in, POLLIN, 0 }, { A.cfd, POLLIN, 0 } };
		if (poll(p, 3, -1) < 0 && errno != EINTR) break;
		if (p[2].revents & POLLIN) { uint64_t n; (void)!read(A.cfd, &n, sizeof(n)); A.caret = !A.caret; draw(); }
		if (p[1].revents && A.in >= 0) helper_read();
		if (p[0].revents & POLLIN) { if (wl_display_dispatch(A.dpy) < 0) break; }
		else if (p[0].revents & (POLLERR | POLLHUP)) break;
	}
	wipe();
	if (A.ok) (void)!write(3, "y", 1);
	helper_stop();
	explicit_bzero(A.cookie, sizeof(A.cookie));
	return A.ok ? 0 : 1;
}
