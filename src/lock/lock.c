/* xde-lock: Xplora DE lock screen.
 * ext-session-lock-v1 client: one lock surface per screen, big clock and
 * date first; any key or click shows the sign in card (avatar, name,
 * password box) in the colors of the theme; the password is checked with PAM (service "xde-lock").
 * Security lives in the compositor: if this program dies, the session stays
 * locked and the compositor starts it again. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#ifndef XDE_GREETER
#include <security/pam_appl.h>
#else
#include <dirent.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "ext-session-lock-v1-client-protocol.h"
#include "../common/paint.h"
#include "../common/look.h"
#include "../common/themefile.h"
#include "../common/image.h"
#include "../common/hidpi.h"
#include <pixman.h>

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif
#define MAXOUT 8
#define PWMAX 256
#define AV 128        /* avatar cache side */
/* public per user pictures for the greeter (sticky, world writable like /tmp):
 * NAME.face and NAME.lock, trusted only when owned by that user */
#define PUBDIR "/var/lib/xplora-de/users"
__attribute__((unused)) static const char *pubdir(void) { const char *d = getenv("XDE_USERS_DIR"); return d && *d ? d : PUBDIR; }

struct out {
	struct wl_output *wl;
	uint32_t name;
	struct wl_surface *surf;
	struct ext_session_lock_surface_v1 *ls;
	int w, h;
	struct wl_buffer *buf;
	void *px;
	size_t size;
	uint32_t *bg;         /* lock picture scaled to cover this screen */
	int bgw, bgh, bggen;
};

enum { HOT_NONE, HOT_GO, HOT_EYE, HOT_SESS, HOT_POWER, HOT_USER = HOT_POWER + 2 };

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
	bool reveal;          /* eye held down: show the typed text */
	long caret_t0;        /* caret blink phase starts at the last key */
	long shake_t0;        /* wrong password shake start, 0 = none */
	int afd;              /* animation timer (caret blink, shake) */
	char pw[PWMAX];
	int pwlen;
	char user[64], display[128];
	struct xde_theme theme;
	const char *datadir;
	char conf[600];
	struct fcft_font *f_clock, *f_date, *f_name, *f_txt;
	int tfd;
	int px, py;           /* pointer on the current surface */
	struct out *pout;
	int hot;              /* what is under it, HOT_* */
	uint32_t *img;        /* lock picture as decoded, NULL = colors of the theme */
	int iw, ih, gen;
	uint32_t *face;       /* AV x AV avatar or NULL (initial letter) */
#ifdef XDE_GREETER
	struct { char name[64], display[128]; uid_t uid; uint32_t *face; } users[16];
	int nusers, cur;
	struct { char name[96], exec[256], id[96]; } sess[16];
	int nsess, scur;
	char msg[160];        /* error from greetd that is not a wrong password */
#endif
} L;

/* ---------- pictures ---------- */
/* scale src to cover w x h (centered crop), opaque */
static uint32_t *scale_cover(uint32_t *src, int iw, int ih, int w, int h) {
	uint32_t *dst = malloc((size_t)w * h * 4);
	if (!dst) return NULL;
	pixman_image_t *si = pixman_image_create_bits(PIXMAN_x8r8g8b8, iw, ih, src, iw * 4);
	pixman_image_t *di = pixman_image_create_bits(PIXMAN_x8r8g8b8, w, h, dst, w * 4);
	double k = (double)w / iw > (double)h / ih ? (double)w / iw : (double)h / ih;
	pixman_transform_t t;
	pixman_transform_init_scale(&t, pixman_double_to_fixed(1 / k), pixman_double_to_fixed(1 / k));
	pixman_transform_translate(&t, NULL, pixman_double_to_fixed((iw * k - w) / 2 / k),
		pixman_double_to_fixed((ih * k - h) / 2 / k));
	pixman_image_set_transform(si, &t);
	pixman_image_set_filter(si, k < 1 ? PIXMAN_FILTER_GOOD : PIXMAN_FILTER_BILINEAR, NULL, 0);
	pixman_image_composite32(PIXMAN_OP_SRC, si, NULL, di, 0, 0, 0, 0, 0, 0, w, h);
	pixman_image_unref(si);
	pixman_image_unref(di);
	for (size_t i = 0; i < (size_t)w * h; i++) dst[i] |= 0xff000000;
	return dst;
}
/* uid >= 0: a file in a shared place, only trusted when it is a plain file of that user */
static uint32_t *load_pic(const char *path, long uid, int *w, int *h, int min_side) {
	struct stat st;
	if (!path || !*path || lstat(path, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > (64 << 20)) return NULL;
	if (uid >= 0 && st.st_uid != (uid_t)uid) return NULL;
	return image_load(path, w, h, min_side);
}
static uint32_t *load_face(const char *path, long uid) {
	int w, h;
	uint32_t *src = load_pic(path, uid, &w, &h, AV);
	if (!src) return NULL;
	uint32_t *f = scale_cover(src, w, h, AV, AV);
	free(src);
	return f;
}
static void set_lock_pic(const char *path, long uid) {
	free(L.img);
	L.img = load_pic(path, uid, &L.iw, &L.ih, 0);
	L.gen++;
}

#ifndef XDE_GREETER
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
	/* Packages install /etc/pam.d/xde-lock. Without it (AppImage, a plain make install) PAM
	 * would fall back to "other", which denies on most distros: use the login stack then. */
	if (!service || !*service)
		service = access("/etc/pam.d/xde-lock", F_OK) == 0 || access("/usr/lib/pam.d/xde-lock", F_OK) == 0 ||
			access("/usr/etc/pam.d/xde-lock", F_OK) == 0 ? "xde-lock" : "login";
	if (pam_start(service, L.user, &c, &h) != PAM_SUCCESS) return false;
	int rc = pam_authenticate(h, 0);
	if (rc == PAM_SUCCESS) rc = pam_acct_mgmt(h, 0);
	if (rc == PAM_SUCCESS) pam_setcred(h, PAM_REFRESH_CRED);
	else fprintf(stderr, "xde-lock: authentication failed (%d bytes): %s\n", L.pwlen, pam_strerror(h, rc));
	pam_end(h, rc);
	return rc == PAM_SUCCESS;
}
#else
/* ---------- greeter: users, sessions, greetd IPC ---------- */
static const char *state_path(void) {
	const char *p = getenv("XDE_GREETER_STATE");
	if (p && *p) return p;
	/* packaged dir, handed to the greeter user by the package install script */
	if (access("/var/cache/xde-greeter", W_OK) == 0) return "/var/cache/xde-greeter/state";
	/* the greeter user's own cache: nothing outside its home to clean up on removal */
	static char path[512];
	const char *home = getenv("HOME");
	if (!home || !*home) { struct passwd *pw = getpwuid(getuid()); home = pw ? pw->pw_dir : "/tmp"; }
	snprintf(path, sizeof(path), "%s/.cache", home);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/.cache/xde-greeter-state", home);
	return path;
}

static void pick_user(int i) {
	if (i < 0 || i >= L.nusers) return;
	L.cur = i;
	snprintf(L.user, sizeof(L.user), "%s", L.users[i].name);
	snprintf(L.display, sizeof(L.display), "%s", L.users[i].display);
	L.face = L.users[i].face;
	char p[600];
	snprintf(p, sizeof(p), "%s/%s.lock", pubdir(), L.users[i].name);
	set_lock_pic(p, L.users[i].uid);
	/* and the theme of that user, published the same way */
	struct stat st;
	snprintf(p, sizeof(p), "%s/%s.theme", pubdir(), L.users[i].name);
	bool ok = lstat(p, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == L.users[i].uid && st.st_size < 256;
	themefile_load(&L.theme, ok ? p : L.conf, L.datadir);
}

static void load_users(void) {
	struct passwd *pw;
	setpwent();
	while ((pw = getpwent()) && L.nusers < 16) {
		if (pw->pw_uid < 1000 || pw->pw_uid >= 60000) continue;
		const char *sh = pw->pw_shell ? pw->pw_shell : "";
		if (strstr(sh, "nologin") || strstr(sh, "/false")) continue;
		int n = L.nusers++;
		snprintf(L.users[n].name, sizeof(L.users[n].name), "%s", pw->pw_name);
		L.users[n].uid = pw->pw_uid;
		char fp[600];
		snprintf(fp, sizeof(fp), "%s/%s.face", pubdir(), pw->pw_name);
		L.users[n].face = load_face(fp, pw->pw_uid);
		/* picture set in another desktop (KDE, GNOME) through AccountsService */
		snprintf(fp, sizeof(fp), "/var/lib/AccountsService/icons/%s", pw->pw_name);
		if (!L.users[n].face) L.users[n].face = load_face(fp, 0);
		snprintf(L.users[n].display, sizeof(L.users[n].display), "%s",
			pw->pw_gecos && *pw->pw_gecos ? pw->pw_gecos : pw->pw_name);
		char *c = strchr(L.users[n].display, ',');
		if (c) *c = 0;
		if (!*L.users[n].display) snprintf(L.users[n].display, sizeof(L.users[n].display), "%s", pw->pw_name);
	}
	endpwent();
}

static void load_sessions(void) {
	const char *dir = getenv("XDE_SESSIONS_DIR");
	if (!dir || !*dir) dir = "/usr/share/wayland-sessions";
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) && L.nsess < 16) {
		size_t n = strlen(e->d_name);
		if (n < 9 || strcmp(e->d_name + n - 8, ".desktop")) continue;
		char path[512], line[512];
		snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
		FILE *f = fopen(path, "r");
		if (!f) continue;
		int k = L.nsess;
		memset(&L.sess[k], 0, sizeof(L.sess[k]));
		bool hidden = false, in = false;
		while (fgets(line, sizeof(line), f)) {
			line[strcspn(line, "\r\n")] = 0;
			if (line[0] == '[') { in = !strcmp(line, "[Desktop Entry]"); continue; }
			if (!in) continue;
			if (!strncmp(line, "Name=", 5)) snprintf(L.sess[k].name, sizeof(L.sess[k].name), "%s", line + 5);
			else if (!strncmp(line, "Exec=", 5)) snprintf(L.sess[k].exec, sizeof(L.sess[k].exec), "%s", line + 5);
			else if (!strcmp(line, "Hidden=true") || !strcmp(line, "NoDisplay=true")) hidden = true;
		}
		fclose(f);
		if (hidden || !*L.sess[k].exec) continue;
		if (!*L.sess[k].name) snprintf(L.sess[k].name, sizeof(L.sess[k].name), "%.*s", (int)(n - 8), e->d_name);
		snprintf(L.sess[k].id, sizeof(L.sess[k].id), "%s", e->d_name);
		L.nsess++;
	}
	closedir(d);
	/* stable order: by name, Xplora DE first */
	for (int i = 0; i < L.nsess; i++)
		for (int j = i + 1; j < L.nsess; j++) {
			bool ix = !strcmp(L.sess[i].id, "xplora-de.desktop"), jx = !strcmp(L.sess[j].id, "xplora-de.desktop");
			if (jx || (!ix && strcmp(L.sess[j].name, L.sess[i].name) < 0)) {
				__typeof__(L.sess[0]) t = L.sess[i]; L.sess[i] = L.sess[j]; L.sess[j] = t;
			}
		}
}

static void load_state(void) {
	char u[64] = "", sid[96] = "";
	FILE *f = fopen(state_path(), "r");
	if (f) {
		if (fgets(u, sizeof(u), f)) u[strcspn(u, "\n")] = 0;
		if (fgets(sid, sizeof(sid), f)) sid[strcspn(sid, "\n")] = 0;
		fclose(f);
	}
	pick_user(0);
	for (int i = 0; i < L.nusers; i++) if (!strcmp(L.users[i].name, u)) pick_user(i);
	for (int i = 0; i < L.nsess; i++) if (!strcmp(L.sess[i].id, sid)) L.scur = i;
}

static void save_state(void) {
	FILE *f = fopen(state_path(), "w");
	if (!f) return;
	fprintf(f, "%s\n%s\n", L.user, L.nsess ? L.sess[L.scur].id : "");
	fclose(f);
}

/* JSON string with escapes; returns bytes written or -1 when it does not fit */
static int jstr(char *o, size_t cap, const char *s) {
	size_t n = 0;
	if (n + 1 >= cap) return -1;
	o[n++] = '"';
	for (; *s; s++) {
		unsigned char c = *s;
		if (n + 7 >= cap) return -1;
		if (c == '"' || c == '\\') { o[n++] = '\\'; o[n++] = c; }
		else if (c < 0x20) n += snprintf(o + n, cap - n, "\\u%04x", c);
		else o[n++] = c;
	}
	o[n++] = '"';
	o[n] = 0;
	return (int)n;
}

static int g_fd = -1;
static bool g_send(const char *json) {
	uint32_t len = strlen(json);
	if (write(g_fd, &len, 4) != 4) return false;
	return write(g_fd, json, len) == (ssize_t)len;
}
static bool g_recv(char *buf, size_t cap) {
	uint32_t len;
	if (read(g_fd, &len, 4) != 4 || len >= cap) return false;
	size_t got = 0;
	while (got < len) {
		ssize_t r = read(g_fd, buf + got, len - got);
		if (r <= 0) return false;
		got += r;
	}
	buf[len] = 0;
	return true;
}
static bool has(const char *buf, const char *key, const char *val) {
	char pat[96];
	snprintf(pat, sizeof(pat), "\"%s\":\"%s\"", key, val);
	if (strstr(buf, pat)) return true;
	snprintf(pat, sizeof(pat), "\"%s\": \"%s\"", key, val);
	return strstr(buf, pat) != NULL;
}

/* Exec line to a JSON array of words (no shell, like greetd wants) */
static void exec_json(char *o, size_t cap, const char *exec) {
	size_t n = 0;
	o[n++] = '[';
	char word[256];
	const char *p = exec;
	bool first = true;
	while (*p) {
		while (*p == ' ') p++;
		if (!*p) break;
		size_t w = 0;
		while (*p && *p != ' ' && w < sizeof(word) - 1) word[w++] = *p++;
		word[w] = 0;
		if (word[0] == '%') continue; /* field codes */
		if (!first) o[n++] = ',';
		first = false;
		int k = jstr(o + n, cap - n - 2, word);
		if (k < 0) break;
		n += k;
	}
	o[n++] = ']';
	o[n] = 0;
}

/* 1 = logged in, 0 = wrong password, -1 = other failure (L.msg says why) */
static int check_password(void) {
	const char *sock = getenv("GREETD_SOCK");
	L.msg[0] = 0;
	if (!sock || !*sock) { snprintf(L.msg, sizeof(L.msg), "greetd is not running"); return -1; }
	g_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", sock);
	if (g_fd < 0 || connect(g_fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		if (g_fd >= 0) close(g_fd);
		g_fd = -1;
		snprintf(L.msg, sizeof(L.msg), "No connection to greetd");
		return -1;
	}
	char buf[4096], req[PWMAX * 6 + 128], tmp[PWMAX * 6 + 8];
	int ret = -1;
	bool sent_pw = false;
	jstr(tmp, sizeof(tmp), L.user);
	snprintf(req, sizeof(req), "{\"type\":\"create_session\",\"username\":%s}", tmp);
	if (!g_send(req)) goto out;
	for (int step = 0; step < 16; step++) {
		if (!g_recv(buf, sizeof(buf))) goto out;
		if (has(buf, "type", "auth_message")) {
			bool secret = has(buf, "auth_message_type", "secret") || has(buf, "auth_message_type", "visible");
			if (secret && sent_pw) { ret = 0; break; } /* asked again: wrong */
			if (secret) {
				if (jstr(tmp, sizeof(tmp), L.pw) < 0) goto out;
				snprintf(req, sizeof(req), "{\"type\":\"post_auth_message_response\",\"response\":%s}", tmp);
				sent_pw = true;
			} else snprintf(req, sizeof(req), "{\"type\":\"post_auth_message_response\"}");
			bool ok = g_send(req);
			explicit_bzero(req, sizeof(req));
			explicit_bzero(tmp, sizeof(tmp));
			if (!ok) goto out;
		} else if (has(buf, "type", "success")) {
			char cmd[1024] = "[\"xplora-de-session\"]";
			if (L.nsess) exec_json(cmd, sizeof(cmd), L.sess[L.scur].exec);
			snprintf(req, sizeof(req), "{\"type\":\"start_session\",\"cmd\":%s,\"env\":[]}", cmd);
			if (!g_send(req) || !g_recv(buf, sizeof(buf))) goto out;
			if (has(buf, "type", "success")) { ret = 1; save_state(); goto done; }
			snprintf(L.msg, sizeof(L.msg), "Couldn't start the session");
			break;
		} else if (has(buf, "type", "error")) {
			if (has(buf, "error_type", "auth_error")) ret = 0;
			else snprintf(L.msg, sizeof(L.msg), "Couldn't sign in");
			break;
		} else goto out;
	}
	g_send("{\"type\":\"cancel_session\"}");
	if (g_recv(buf, sizeof(buf))) {}
	goto done;
out:
	if (!L.msg[0]) snprintf(L.msg, sizeof(L.msg), "greetd communication error");
	ret = -1;
done:
	explicit_bzero(req, sizeof(req));
	explicit_bzero(tmp, sizeof(tmp));
	close(g_fd);
	g_fd = -1;
	return ret;
}

static void power(const char *what) {
	const char *cmd = getenv("XDE_POWER_CMD"); /* tests: a command that gets the action as $1 */
	if (fork() == 0) {
		if (cmd && *cmd) execl("/bin/sh", "/bin/sh", "-c", cmd, "sh", what, (void *)NULL);
		else execlp("systemctl", "systemctl", what, (void *)NULL);
		_exit(127);
	}
}
#endif

/* ---------- layout shared by drawing and clicks ---------- */
struct box { int x, y, w, h; };
static inline bool inside(struct box b, int x, int y) { return x >= b.x && y >= b.y && x < b.x + b.w && y < b.y + b.h; }
#ifdef XDE_GREETER
/* a row under the card; with more users than room it follows the chosen one */
#define USER_W 116
static struct box user_box(struct out *o, int i) {
	int fit = (o->w - 48) / USER_W, n = L.nusers < fit ? L.nusers : fit, first = L.cur - n / 2;
	if (first > L.nusers - n) first = L.nusers - n;
	if (first < 0) first = 0;
	if (i < first || i >= first + n) return (struct box){ 0, 0, 0, 0 };
	return (struct box){ o->w / 2 - n * USER_W / 2 + (i - first) * USER_W + 4, o->h / 2 + 152, USER_W - 8, 84 };
}
static struct box sess_box(struct out *o) { return (struct box){ 24, o->h - 60, 240, 36 }; }
static struct box pow_box(struct out *o, int i) { return (struct box){ o->w - 24 - (2 - i) * 124 - (1 - i) * 8, o->h - 60, 124, 36 }; }
#endif

/* ---------- drawing ---------- */
static void text_c(struct canvas *c, struct fcft_font *f, const char *s, int cx, int base, uint32_t col) {
	int w = paint_text_width(f, s);
	paint_text(c, f, s, cx - w / 2, base, c->w, col);
}

static long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}
#define BLINK_MS 530
#define SHAKE_MS 420

/* background: the lock picture (darker behind the sign in card), or the
 * desktop color of the theme running into its panel color */
static void paint_bg(struct out *o, struct canvas *c, int x0, int y0, int x1, int y1) {
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	int W = paint_pw(c), H = paint_ph(c);
	x0 = paint_at(c, x0); y0 = paint_at(c, y0); x1 = paint_at(c, x1); y1 = paint_at(c, y1);
	if (x1 > W) x1 = W;
	if (y1 > H) y1 = H;
	if (L.img && (!o->bg || o->bgw != W || o->bgh != H || o->bggen != L.gen)) {
		free(o->bg);
		o->bg = scale_cover(L.img, L.iw, L.ih, W, H);
		o->bgw = W; o->bgh = H; o->bggen = L.gen;
	}
	if (L.img && o->bg) {
		for (int y = y0; y < y1; y++) {
			const uint32_t *s = o->bg + (size_t)y * W;
			uint32_t *row = c->px + (size_t)y * W;
			for (int x = x0; x < x1; x++) {
				uint32_t p = s[x];
				/* 62.5% behind the card, 87.5% under the clock: shifts only, no overflow */
				row[x] = L.signin ? 0xff000000 | (((p & 0xfefefe) >> 1) + ((p & 0xf8f8f8) >> 3))
					: 0xff000000 | ((p & 0xffffff) - ((p & 0xf8f8f8) >> 3));
			}
		}
		return;
	}
	for (int y = y0; y < y1; y++) {
		uint32_t px = look_mix(L.theme.desktop, L.theme.menu_bg, y / (float)H);
		uint32_t *row = c->px + (size_t)y * W;
		for (int x = x0; x < x1; x++) row[x] = px;
	}
}

/* round avatar: the picture when there is one, else the initial on the accent */
static void draw_avatar(struct canvas *c, int cx, int cy, int r, const uint32_t *face,
		const char *name, struct fcft_font *f, int base) {
	int w = paint_pw(c), h = paint_ph(c), ucx = cx;
	cx = paint_at(c, cx); cy = paint_at(c, cy); r = paint_at(c, r);
	for (int y = -r; y <= r; y++)
		for (int x = -r; x <= r; x++) {
			float d = r - sqrtf((float)(x * x + y * y));
			if (d <= -1) continue;
			int px = cx + x, py = cy + y;
			if (px < 0 || py < 0 || px >= w || py >= h) continue;
			float cov = d >= 0 ? 1 : 1 + d;
			uint32_t col = L.theme.accent | 0xff000000;
			if (face) {
				int fx = (x + r) * AV / (2 * r + 1), fy = (y + r) * AV / (2 * r + 1);
				col = face[fy * AV + fx] | 0xff000000;
			}
			uint32_t *p = &c->px[(size_t)py * w + px];
			*p = over(premul(col, cov), *p);
		}
	if (face) return;
	char ini[2] = { (char)(name[0] >= 'a' && name[0] <= 'z' ? name[0] - 32 : name[0]), 0 };
	text_c(c, f, ini, ucx, base, look_on_accent(&L.theme));
}

/* password field position (without the shake offset) */
static struct box field_box(struct out *o) { return (struct box){ o->w / 2 - 150, o->h / 2 - 40 + 92, 300, 36 }; }
/* the sign in card around it */
static struct box card_box(struct out *o) { return (struct box){ o->w / 2 - 180, o->h / 2 - 168, 360, 304 }; }
/* everything the field can touch: shake room + the message line below */
static struct box field_area(struct out *o) {
	struct box f = field_box(o);
	return (struct box){ o->w / 2 - 166, f.y - 2, 332, f.h + 46 };
}
/* the arrow next to the text box ends the 300 wide row */
#define GO_W 36
static struct box go_box(struct out *o) { struct box f = field_box(o); return (struct box){ f.x + f.w - GO_W, f.y, GO_W, f.h }; }
static struct box eye_box(struct out *o) { struct box f = field_box(o); return (struct box){ f.x + f.w - GO_W - 6 - 32, f.y + 4, 28, f.h - 8 }; }
static bool caps_on(void) {
	return L.xs && xkb_state_mod_name_is_active(L.xs, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_LOCKED) > 0;
}
static bool caret_visible(void) {
	if (!L.signin || L.checking) return false;
	return ((now_ms() - L.caret_t0) / BLINK_MS) % 2 == 0;
}
static int shake_dx(void) {
	if (!L.shake_t0) return 0;
	long t = now_ms() - L.shake_t0;
	if (t >= SHAKE_MS) return 0;
	float k = 1.0f - (float)t / SHAKE_MS;
	return (int)lroundf(sinf(t / 1000.0f * 2 * 3.14159f * 9) * 12 * k);
}

/* a message that must stay inside the card */
static void text_card(struct canvas *c, const char *s, int cx, int base, int w, uint32_t col) {
	char b[200];
	snprintf(b, sizeof(b) - 4, "%s", s);
	for (size_t n = strlen(b); n && paint_text_width(L.f_txt, b) > w; ) {
		do n--; while (n && ((unsigned char)b[n] & 0xc0) == 0x80);
		strcpy(b + n, "…");
	}
	text_c(c, L.f_txt, b, cx, base, col);
}

static void draw_field(struct canvas *c, struct out *o) {
	const struct xde_theme *t = &L.theme;
	struct box f = field_box(o), go = go_box(o);
	int sh = shake_dx(), bw = f.w - GO_W - 6, bh = f.h, bx = f.x + sh, by = f.y;
	look_field(c, bx, by, bw, bh, t, true);
	int tx = bx + 12, maxx = bx + bw - 38;
	int caret_x = tx;
	if (L.checking) {
		paint_text(c, L.f_txt, "Checking…", tx, by + 23, maxx, t->bar_fg2);
	} else if (L.pwlen == 0) {
		paint_text(c, L.f_txt, "Password", tx + 4, by + 23, maxx, t->bar_fg2);
	} else if (L.reveal) {
		int tw = paint_text_width(L.f_txt, L.pw);
		paint_text(c, L.f_txt, L.pw, tx, by + 23, maxx, t->bar_fg);
		caret_x = tx + (tw < maxx - tx ? tw : maxx - tx) + 1;
	} else {
		/* one dot per character, as many as fit */
		int n = 0;
		for (int i = 0; i < L.pwlen; i++) if (((unsigned char)L.pw[i] & 0xc0) != 0x80) n++;
		int fit = (maxx - tx) / 11;
		int show = n < fit ? n : fit;
		for (int i = 0; i < show; i++) paint_dot(c, tx + 4 + i * 11, by + bh / 2, 3.4f, t->bar_fg);
		caret_x = tx + 4 + show * 11 - 3;
	}
	if (caret_visible()) paint_fill(c, caret_x, by + 9, 1, bh - 18, t->bar_fg);
	/* eye: hold to see the password */
	if (L.pwlen && !L.checking) {
		struct box e = eye_box(o);
		if ((L.hot == HOT_EYE && L.pout == o) || L.reveal) look_hover(c, e.x + sh, e.y, e.w, e.h, t);
		look_eye(c, e.x + sh + e.w / 2.0f, e.y + e.h / 2.0f, t->bar_fg);
	}
	look_button(c, go.x + sh, go.y, go.w, go.h, t, L.hot == HOT_GO && L.pout == o, false);
	float ax = go.x + sh + go.w / 2.0f, ay = go.y + go.h / 2.0f;
	paint_line(c, ax - 7, ay, ax + 7, ay, 1.4f, t->bar_fg);
	paint_line(c, ax + 2, ay - 5, ax + 7, ay, 1.4f, t->bar_fg);
	paint_line(c, ax + 2, ay + 5, ax + 7, ay, 1.4f, t->bar_fg);
	const char *msg = NULL;
	if (L.wrong) msg = "The password is incorrect. Try again.";
#ifdef XDE_GREETER
	if (!msg && L.msg[0]) msg = L.msg;
#endif
	if (msg) text_card(c, msg, o->w / 2, by + bh + 28, 328, t->close_hover);
	else if (caps_on()) text_card(c, "Caps Lock is on", o->w / 2, by + bh + 28, 328, t->bar_fg2);
}

/* text straight on the background: white over a picture (with a soft edge, any
 * picture works), else the text color that goes with the theme */
static void text_bg(struct canvas *c, struct fcft_font *f, const char *s, int cx, int base) {
	if (L.img) {
		text_c(c, f, s, cx, base + 1, 0x60000000);
		text_c(c, f, s, cx + 1, base + 2, 0x40000000);
	}
	text_c(c, f, s, cx, base, L.img ? 0xffffffff : L.theme.bar_fg);
}

static void draw(struct out *o);
/* repaint just the field (caret blink, typing, shake): tiny damage, no full redraw */
static void draw_field_only(struct out *o) {
	if (!o->ls || !o->w || !o->buf || !L.signin) return;
	struct canvas c = hidpi_canvas(o->surf, o->w, o->h);
	if ((size_t)c.pw * c.ph * 4 != o->size) { draw(o); return; } /* the scale just changed */
	c.px = o->px;
	struct box ar = field_area(o);
	paint_fill(&c, ar.x, ar.y, ar.w, ar.h, L.theme.menu_bg | 0xff000000);
	draw_field(&c, o);
	wl_surface_attach(o->surf, o->buf, 0, 0);
	hidpi_damage(o->surf, ar.x, ar.y, ar.w, ar.h);
	wl_surface_commit(o->surf);
}
static void draw_fields(void) {
	for (int i = 0; i < L.nout; i++) draw_field_only(&L.outs[i]);
}

/* caret blinks only while the card is up; the shake runs at ~60 fps for 0.4 s */
static void anim_arm(void) {
	struct itimerspec its = { 0 };
	long t = now_ms();
	if (L.shake_t0 && t - L.shake_t0 < SHAKE_MS) {
		its.it_value.tv_nsec = 16 * 1000000L;
	} else if (L.signin && !L.checking) {
		L.shake_t0 = 0;
		long left = BLINK_MS - (t - L.caret_t0) % BLINK_MS;
		its.it_value.tv_sec = left / 1000;
		its.it_value.tv_nsec = (left % 1000) * 1000000L + 1000000L;
	} else L.shake_t0 = 0;
	timerfd_settime(L.afd, 0, &its, NULL);
}

static void draw(struct out *o) {
	if (!o->ls || !o->w) return;
	int w = o->w, h = o->h;
	struct canvas c = hidpi_canvas(o->surf, w, h);
	size_t size = (size_t)c.pw * c.ph * 4;
	if (!o->buf || size != o->size) {
		if (o->buf) { wl_buffer_destroy(o->buf); munmap(o->px, o->size); }
		int fd = memfd_create("xde-lock", MFD_CLOEXEC);
		if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); o->buf = NULL; return; }
		o->px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		struct wl_shm_pool *pool = wl_shm_create_pool(L.shm, fd, size);
		o->buf = wl_shm_pool_create_buffer(pool, 0, c.pw, c.ph, c.pw * 4, WL_SHM_FORMAT_XRGB8888);
		wl_shm_pool_destroy(pool);
		close(fd);
		o->size = size;
	}
	c.px = o->px;
	paint_bg(o, &c, 0, 0, w, h);
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	char hm[16], date[96];
	strftime(hm, sizeof(hm), "%H:%M", &tm);
	static const char *days[] = { "Sunday", "Monday", "Tuesday", "Wednesday",
		"Thursday", "Friday", "Saturday" };
	static const char *months[] = { "January", "February", "March", "April", "May", "June",
		"July", "August", "September", "October", "November", "December" };
	snprintf(date, sizeof(date), "%s, %s %d", days[tm.tm_wday], months[tm.tm_mon], tm.tm_mday);
	/* the clock keeps its place when the card comes up, small screens get a short one */
	struct box card = card_box(o);
	int clock = h / 4 + 64 < card.y - 76 ? h / 4 + 64 : card.y - 76;
	if (clock >= 88 || !L.signin) {
		if (clock < 88) clock = h / 4 + 64;
		text_bg(&c, L.f_clock, hm, w / 2, clock);
		text_bg(&c, L.f_date, date, w / 2, clock + 48);
	} else text_bg(&c, L.f_date, hm, w / 2, card.y - 24);
	if (!L.signin) text_bg(&c, L.f_txt, "Press any key or click to sign in", w / 2, h - 56);
	else {
		const struct xde_theme *t = &L.theme;
		int cy = h / 2 - 80;
		look_panel(&c, card.x, card.y, card.w, card.h, t);
		draw_avatar(&c, w / 2, cy, 60, L.face, L.display, L.f_clock, cy + 34);
		text_c(&c, L.f_name, L.display, w / 2, cy + 102, t->bar_fg);
		draw_field(&c, o);
#ifdef XDE_GREETER
		for (int i = 0; L.nusers > 1 && i < L.nusers; i++) {
			struct box b = user_box(o, i);
			if (!b.w) continue;
			if (i == L.cur) look_sel(&c, b.x, b.y, b.w, b.h, t);
			else if (L.pout == o && L.hot == HOT_USER + i) look_hover(&c, b.x, b.y, b.w, b.h, t);
			draw_avatar(&c, b.x + b.w / 2, b.y + 32, 22, L.users[i].face, L.users[i].display, L.f_name, b.y + 40);
			/* long names end in the first word */
			char nm[128];
			snprintf(nm, sizeof(nm), "%s", L.users[i].display);
			if (paint_text_width(L.f_txt, nm) > b.w - 8) nm[strcspn(nm, " ")] = 0;
			text_bg(&c, L.f_txt, nm, b.x + b.w / 2, b.y + 74);
		}
		/* session at the bottom left, power at the bottom right */
		if (L.nsess) {
			struct box b = sess_box(o);
			look_button(&c, b.x, b.y, b.w, b.h, t, L.pout == o && L.nsess > 1 && L.hot == HOT_SESS, false);
			paint_text(&c, L.f_txt, L.sess[L.scur].name, b.x + 14, b.y + 23, b.x + b.w - 30, t->bar_fg);
			if (L.nsess > 1) look_chevron(&c, b.x + b.w - 18, b.y + b.h / 2.0f, 4, 1, 1.4f, t->bar_fg);
		}
		for (int i = 0; i < 2; i++) {
			struct box b = pow_box(o, i);
			const char *l = i ? "Shut down" : "Restart";
			look_button(&c, b.x, b.y, b.w, b.h, t, L.pout == o && L.hot == HOT_POWER + i, false);
			paint_text(&c, L.f_txt, l, b.x + 36, b.y + 23, b.x + b.w, t->bar_fg);
			float px = b.x + 20, py = b.y + b.h / 2.0f;
			/* circle open at the top, with an arrow head or a bar in the gap */
			for (int k = 0; k < 18; k++) {
				float a0 = -0.9f + k * 0.277f, a1 = a0 + 0.277f;
				paint_line(&c, px + 7 * cosf(a0), py + 7 * sinf(a0), px + 7 * cosf(a1), py + 7 * sinf(a1), 1.3f, t->bar_fg);
			}
			if (i) paint_line(&c, px, py - 9, px, py - 1, 1.3f, t->bar_fg);
			else {
				paint_line(&c, px + 5, py - 9.5f, px + 4.4f, py - 5, 1.3f, t->bar_fg);
				paint_line(&c, px + 4.4f, py - 5, px + 9, py - 4.6f, 1.3f, t->bar_fg);
			}
		}
#endif
	}
	hidpi_attach(o->surf, o->buf, w, h);
	wl_surface_commit(o->surf);
}

static void draw_all(void) {
	for (int i = 0; i < L.nout; i++) draw(&L.outs[i]);
}
static void rescale(void *d) { draw_all(); }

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
	hidpi_add(o->surf, rescale, NULL);
	o->ls = ext_session_lock_v1_get_lock_surface(L.lock, o->surf, o->wl);
	ext_session_lock_surface_v1_add_listener(o->ls, &ls_l, o);
}

static void lk_locked(void *d, struct ext_session_lock_v1 *l) {
	L.locked = true;
	/* every screen is covered: the shell may let the computer sleep now */
	const char *fd = getenv("XDE_LOCK_READY_FD");
	if (fd && atoi(fd) > 2) {
		(void)!write(atoi(fd), "1", 1);
		close(atoi(fd));
		unsetenv("XDE_LOCK_READY_FD");
	}
}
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
#ifndef XDE_GREETER
	bool ok = check_password();
#else
	int r = check_password();
	bool ok = r == 1;
	if (r < 0) { /* not a password problem: keep the card, show why */
		explicit_bzero(L.pw, sizeof(L.pw));
		L.pwlen = 0;
		L.checking = false;
		draw_all();
		anim_arm();
		return;
	}
#endif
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
	L.shake_t0 = now_ms();
	L.caret_t0 = L.shake_t0;
	draw_all();
	anim_arm();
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
	bool was_signin = L.signin;
	if (!L.signin) {
		L.signin = true;
		L.wrong = false;
		L.caret_t0 = now_ms();
		/* a printable first key already starts the password */
		if (sym == XKB_KEY_Return || sym == XKB_KEY_Escape || sym == XKB_KEY_space) { draw_all(); anim_arm(); return; }
	}
	if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { submit(); return; }
#ifdef XDE_GREETER
	if (sym == XKB_KEY_Up || sym == XKB_KEY_Down || sym == XKB_KEY_F2) {
		if (sym == XKB_KEY_F2) { if (L.nsess) L.scur = (L.scur + 1) % L.nsess; }
		else if (L.nusers) pick_user((L.cur + (sym == XKB_KEY_Down ? 1 : L.nusers - 1)) % L.nusers);
		L.wrong = false; L.msg[0] = 0;
		draw_all();
		return;
	}
#endif
	L.caret_t0 = now_ms(); /* caret stays solid while typing */
	if (sym == XKB_KEY_Escape) {
		explicit_bzero(L.pw, sizeof(L.pw));
		L.pwlen = 0;
		L.signin = false;
		L.wrong = false;
		L.reveal = false;
		draw_all();
		anim_arm();
		return;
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
	if (L.wrong && L.pwlen) L.wrong = false;
	if (was_signin) draw_fields(); else draw_all();
	anim_arm();
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
	if (!L.xs) return;
	bool caps = caps_on();
	xkb_state_update_mask(L.xs, dep, lat, lock, 0, 0, grp);
	if (caps != caps_on()) draw_fields(); /* Caps Lock warning */
}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t de) {}
static const struct wl_keyboard_listener kbd_l = {
	.keymap = k_keymap, .enter = k_enter, .leave = k_leave, .key = k_key, .modifiers = k_mods, .repeat_info = k_repeat,
};

static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *su, wl_fixed_t x, wl_fixed_t y) {
	L.pout = NULL;
	for (int i = 0; i < L.nout; i++) if (L.outs[i].surf == su) L.pout = &L.outs[i];
	L.px = wl_fixed_to_int(x); L.py = wl_fixed_to_int(y);
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *su) {
	struct out *o = L.pout;
	L.pout = NULL;
	if (L.hot && o) { L.hot = HOT_NONE; draw(o); }
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
	L.px = wl_fixed_to_int(x); L.py = wl_fixed_to_int(y);
	/* redraw only when the item under the pointer changes */
	int now = HOT_NONE;
	if (L.pout && L.signin) {
		if (inside(go_box(L.pout), L.px, L.py)) now = HOT_GO;
		if (L.pwlen && inside(eye_box(L.pout), L.px, L.py)) now = HOT_EYE;
#ifdef XDE_GREETER
		for (int i = 0; i < L.nusers && L.nusers > 1; i++) if (inside(user_box(L.pout, i), L.px, L.py)) now = HOT_USER + i;
		if (inside(sess_box(L.pout), L.px, L.py)) now = HOT_SESS;
		for (int i = 0; i < 2; i++) if (inside(pow_box(L.pout, i), L.px, L.py)) now = HOT_POWER + i;
#endif
	}
	if (now == L.hot) return;
	int was = L.hot;
	L.hot = now;
	if (L.pout && (was > HOT_EYE || now > HOT_EYE)) draw(L.pout);
	else if (L.pout) draw_field_only(L.pout);
}
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st) {
	if (st != WL_POINTER_BUTTON_STATE_PRESSED) {
		if (L.reveal) { L.reveal = false; draw_fields(); }
		return;
	}
	if (L.checking) return;
	if (!L.signin) { L.signin = true; L.caret_t0 = now_ms(); draw_all(); anim_arm(); return; }
	if (L.pout && L.pwlen && inside(eye_box(L.pout), L.px, L.py)) { L.reveal = true; draw_fields(); return; }
	if (L.pout && inside(go_box(L.pout), L.px, L.py)) { submit(); return; }
#ifdef XDE_GREETER
	if (!L.pout) return;
	for (int i = 0; i < L.nusers && L.nusers > 1; i++)
		if (inside(user_box(L.pout, i), L.px, L.py) && i != L.cur) {
			pick_user(i);
			explicit_bzero(L.pw, sizeof(L.pw)); L.pwlen = 0; L.wrong = false; L.msg[0] = 0;
			draw_all();
			return;
		}
	if (L.nsess > 1 && inside(sess_box(L.pout), L.px, L.py)) { L.scur = (L.scur + 1) % L.nsess; draw_all(); return; }
	if (inside(pow_box(L.pout, 0), L.px, L.py)) power("reboot");
	if (inside(pow_box(L.pout, 1), L.px, L.py)) power("poweroff");
#endif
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
	hidpi_global(r, name, iface);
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
		if (o->surf) { hidpi_del(o->surf); wl_surface_destroy(o->surf); }
		if (o->buf) { wl_buffer_destroy(o->buf); munmap(o->px, o->size); }
		free(o->bg);
		wl_output_destroy(o->wl);
		*o = L.outs[--L.nout];
		if (o != &L.outs[L.nout] && o->ls)
			ext_session_lock_surface_v1_set_user_data(o->ls, o);
		return;
	}
}
static const struct wl_registry_listener reg_l = { .global = reg_global, .global_remove = reg_remove };

int main(void) {
	char confdir[512];
	L.datadir = getenv("XDE_DATA_DIR");
	if (!L.datadir) L.datadir = XDE_DATADIR;
	themefile_paths(confdir, sizeof(confdir), L.conf, sizeof(L.conf));
#ifdef XDE_GREETER
	signal(SIGCHLD, SIG_IGN); /* power commands */
	load_users();
	load_sessions();
	load_state();
	if (!L.nusers) { snprintf(L.user, sizeof(L.user), "root"); snprintf(L.display, sizeof(L.display), "Administrator"); }
	if (0) {
#endif
	struct passwd *pw = getpwuid(getuid());
	if (!pw) { fprintf(stderr, "xde-lock: who am I?\n"); return 1; }
	snprintf(L.user, sizeof(L.user), "%s", pw->pw_name);
	/* GECOS full name if there is one */
	snprintf(L.display, sizeof(L.display), "%s", pw->pw_gecos && *pw->pw_gecos ? pw->pw_gecos : pw->pw_name);
	char *comma = strchr(L.display, ',');
	if (comma) *comma = 0;
	if (!*L.display) snprintf(L.display, sizeof(L.display), "%s", L.user);
#ifdef XDE_GREETER
	}
#endif

#ifdef XDE_GREETER
	if (!L.nusers) themefile_load(&L.theme, L.conf, L.datadir); /* else it came with the user */
#else
	themefile_load(&L.theme, L.conf, L.datadir);
	{
		/* lock picture: lock_wallpaper, empty = same as the desktop, "none" = colors of the theme */
		char lw[512] = "";
		themefile_conf_get(L.conf, "lock_wallpaper", lw, sizeof(lw), "");
		if (!*lw) themefile_conf_get(L.conf, "wallpaper", lw, sizeof(lw), "");
		if (strcmp(lw, "none")) set_lock_pic(lw, -1);
		char fp[600];
		const char *hm = getenv("HOME");
		snprintf(fp, sizeof(fp), "%s/.face", hm && *hm ? hm : pw->pw_dir);
		L.face = load_face(fp, -1);
		snprintf(fp, sizeof(fp), "/var/lib/AccountsService/icons/%s", L.user);
		if (!L.face) L.face = load_face(fp, 0);
	}
#endif
	fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
	L.f_clock = paint_font("pixelsize=96");
	L.f_date = paint_font("pixelsize=24");
	L.f_name = paint_font("pixelsize=22");
	L.f_txt = paint_font("pixelsize=14");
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

	L.afd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);

	while (!L.done) {
		wl_display_flush(L.dpy);
		struct pollfd fds[3] = { { wl_display_get_fd(L.dpy), POLLIN, 0 }, { L.tfd, POLLIN, 0 }, { L.afd, POLLIN, 0 } };
		if (poll(fds, 3, -1) < 0 && errno != EINTR) break;
		if (fds[2].revents & POLLIN) { uint64_t n; (void)!read(L.afd, &n, sizeof(n)); draw_fields(); anim_arm(); }
		if (fds[0].revents & POLLIN) { if (wl_display_dispatch(L.dpy) < 0) break; }
		else if (fds[0].revents & (POLLERR | POLLHUP)) break;
		if (fds[1].revents & POLLIN) { uint64_t n; (void)!read(L.tfd, &n, sizeof(n)); draw_all(); }
	}
	explicit_bzero(L.pw, sizeof(L.pw));
	wl_display_disconnect(L.dpy);
	return L.done ? 0 : 1;
}
