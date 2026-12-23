#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-login.h>
#include "shell.h"
#include "net.h"
#include "session.h"
#include "../common/apps.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"

#ifndef XDE_LIBEXECDIR
#define XDE_LIBEXECDIR "/usr/lib"
#endif
#define LOGIN1 "org.freedesktop.login1"
#define PK "org.freedesktop.PolicyKit1"
#define AGENT "/org/xploradE/PolicyKit1/AuthenticationAgent"

static struct {
	sd_bus *user, *sys;
	/* suspend */
	int sleep_fd;          /* logind delay inhibitor, -1 = not held */
	int ready_fd;          /* the locker writes here once the screen is covered */
	/* keep awake */
	struct zwp_idle_inhibit_manager_v1 *iim;
	struct zwp_idle_inhibitor_v1 *inh;
	struct wl_surface *inh_surf;
	struct awake { uint32_t cookie; sd_bus_track *track; char app[64]; } awake[32];
	int nawake;
	uint32_t next_cookie;
	/* polkit */
	char pk_owner[64];     /* polkitd's unique name: only it may ask for passwords */
	bool pk_ok;
	char sess[64];
	struct req {
		sd_bus_message *m;
		char *cookie, *text; /* text: what xde-auth reads on stdin */
	} req[8];
	int nreq, auth_fd;
	pid_t auth_pid;        /* the first request's window */
	/* media */
	struct player { char name[128]; int state; } pl[8]; /* 0 ?, 1 stopped, 2 paused, 3 playing */
	int npl, waiting;
	char media_cmd[16], last_player[128];
} s = { .sleep_fd = -1, .ready_fd = -1, .auth_fd = -1, .next_cookie = 1 };

static int ignore(sd_bus_message *m, void *u, sd_bus_error *e) { return 0; }

/* ---------- lock before suspend ---------- */

static int got_inhibit(sd_bus_message *m, void *u, sd_bus_error *e) {
	int fd;
	if (sd_bus_message_is_method_error(m, NULL) || sd_bus_message_read(m, "h", &fd) < 0) return 0;
	if (s.sleep_fd >= 0) close(s.sleep_fd);
	s.sleep_fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
	return 0;
}
static void hold_sleep(void) {
	sd_bus_call_method_async(s.sys, NULL, LOGIN1, "/org/freedesktop/login1", LOGIN1 ".Manager", "Inhibit",
		got_inhibit, NULL, "ssss", "sleep", "Xplora DE", "Lock the screen before suspend", "delay");
}
static void let_sleep(void) {
	if (s.sleep_fd >= 0) close(s.sleep_fd);
	s.sleep_fd = -1;
	if (s.ready_fd >= 0) close(s.ready_fd);
	s.ready_fd = -1;
}
static bool lock_wanted(void) {
	char v[8];
	themefile_conf_get(b.conf, "lock_on_sleep", v, sizeof(v), "1");
	return atoi(v) != 0;
}
/* the locker tells through XDE_LOCK_READY_FD when the screen is covered */
static void lock_now(void) {
	int p[2];
	if (s.ready_fd >= 0 || pipe2(p, O_CLOEXEC)) return;
	const char *cmd = getenv("XDE_LOCKER");
	if (!cmd || !*cmd) cmd = "xde-lock";
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		if (fork() == 0) {
			char n[12];
			int fd = fcntl(p[1], F_DUPFD, 3);
			snprintf(n, sizeof(n), "%d", fd);
			setenv("XDE_LOCK_READY_FD", n, 1);
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			execl("/bin/sh", "/bin/sh", "-c", cmd, (void *)NULL);
		}
		_exit(0);
	}
	if (pid > 0) waitpid(pid, NULL, 0);
	close(p[1]);
	s.ready_fd = p[0];
}
static int on_sleep(sd_bus_message *m, void *u, sd_bus_error *e) {
	int going;
	if (sd_bus_message_read(m, "b", &going) < 0) return 0;
	if (!going) { hold_sleep(); return 0; }
	if (lock_wanted()) lock_now(); /* let_sleep() runs when the locker is up (logind waits 5 s at most) */
	else let_sleep();
	return 0;
}
static int on_lock(sd_bus_message *m, void *u, sd_bus_error *e) { lock_now(); return 0; } /* loginctl lock-session */

/* ---------- keep the screen on ---------- */

static void inhibit_sync(void) {
	bool want = s.nawake > 0;
	if (s.inh && (!want || !s.inh_surf)) { zwp_idle_inhibitor_v1_destroy(s.inh); s.inh = NULL; }
	if (want && !s.inh && s.iim && s.inh_surf)
		s.inh = zwp_idle_inhibit_manager_v1_create_inhibitor(s.iim, s.inh_surf);
}
void session_bind_inhibit(struct wl_registry *r, uint32_t name) {
	s.iim = wl_registry_bind(r, name, &zwp_idle_inhibit_manager_v1_interface, 1);
}
void session_surface(struct wl_surface *surf, bool gone) {
	if (gone && surf == s.inh_surf) s.inh_surf = NULL;
	else if (!gone && !s.inh_surf) s.inh_surf = surf;
	inhibit_sync();
}
static void awake_drop(int i) {
	sd_bus_track_unref(s.awake[i].track);
	s.awake[i] = s.awake[--s.nawake];
	inhibit_sync();
}
static int awake_gone(sd_bus_track *t, void *u) { /* the app quit without saying */
	for (int i = 0; i < s.nawake; i++) if (s.awake[i].track == t) { awake_drop(i); break; }
	return 0;
}
static int m_inhibit(sd_bus_message *m, void *u, sd_bus_error *e) {
	const char *app, *why;
	int r = sd_bus_message_read(m, "ss", &app, &why);
	if (r < 0) return r;
	if (s.nawake == 32) return -EMFILE;
	struct awake *a = &s.awake[s.nawake];
	*a = (struct awake){ .cookie = s.next_cookie++ };
	snprintf(a->app, sizeof(a->app), "%s", app);
	r = sd_bus_track_new(s.user, &a->track, awake_gone, NULL);
	if (r < 0) return r;
	sd_bus_track_add_sender(a->track, m);
	s.nawake++;
	inhibit_sync();
	return sd_bus_reply_method_return(m, "u", a->cookie);
}
static int m_uninhibit(sd_bus_message *m, void *u, sd_bus_error *e) {
	uint32_t c;
	int r = sd_bus_message_read(m, "u", &c);
	if (r < 0) return r;
	for (int i = 0; i < s.nawake; i++) if (s.awake[i].cookie == c) { awake_drop(i); break; }
	return sd_bus_reply_method_return(m, "");
}
static int m_has(sd_bus_message *m, void *u, sd_bus_error *e) { return sd_bus_reply_method_return(m, "b", s.nawake > 0); }
static int m_lock(sd_bus_message *m, void *u, sd_bus_error *e) { lock_now(); return sd_bus_reply_method_return(m, ""); }
static int m_false(sd_bus_message *m, void *u, sd_bus_error *e) { return sd_bus_reply_method_return(m, "b", 0); }
static int m_ok(sd_bus_message *m, void *u, sd_bus_error *e) { return sd_bus_reply_method_return(m, ""); }
static const sd_bus_vtable saver_vt[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Inhibit", "ss", "u", m_inhibit, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("UnInhibit", "u", "", m_uninhibit, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Lock", "", "", m_lock, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("GetActive", "", "b", m_false, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("SimulateUserActivity", "", "", m_ok, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END
};
static const sd_bus_vtable pm_vt[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Inhibit", "ss", "u", m_inhibit, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("UnInhibit", "u", "", m_uninhibit, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("HasInhibit", "", "b", m_has, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END
};

/* ---------- polkit agent ---------- */

static void auth_start(void) {
	if (!s.nreq || s.auth_pid > 0) return;
	int in[2], out[2];
	if (pipe2(in, O_CLOEXEC)) return;
	if (pipe2(out, O_CLOEXEC)) { close(in[0]); close(in[1]); return; }
	const char *exe = getenv("XDE_AUTH");
	pid_t pid = fork();
	if (pid == 0) {
		dup2(in[0], 0);
		dup2(out[1], 3); /* 'y' here = authenticated */
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		execl(exe && *exe ? exe : XDE_LIBEXECDIR "/xde-auth", "xde-auth", (void *)NULL);
		_exit(127);
	}
	close(in[0]);
	close(out[1]);
	if (pid > 0) {
		/* fits the pipe: message, cookie and names are far below 64 KB */
		fcntl(in[1], F_SETFL, O_NONBLOCK);
		(void)!write(in[1], s.req[0].text, strlen(s.req[0].text));
		s.auth_pid = pid;
		s.auth_fd = out[0];
	} else close(out[0]);
	close(in[1]);
}
static void req_free(int i) {
	sd_bus_message_unref(s.req[i].m);
	free(s.req[i].cookie);
	free(s.req[i].text);
	s.nreq--;
	memmove(&s.req[i], &s.req[i + 1], (s.nreq - i) * sizeof(s.req[0]));
}
static void auth_done(void) {
	char c = 0;
	(void)!read(s.auth_fd, &c, 1);
	close(s.auth_fd);
	s.auth_fd = -1;
	waitpid(s.auth_pid, NULL, 0);
	s.auth_pid = 0;
	if (s.nreq && s.req[0].m) {
		if (c == 'y') sd_bus_reply_method_return(s.req[0].m, "");
		else sd_bus_reply_method_errorf(s.req[0].m, PK ".Error.Cancelled", "The user closed the window");
	}
	if (s.nreq) req_free(0);
	auth_start();
}
/* one line per field: xde-auth reads "key value\n" */
static void put(FILE *f, const char *k, const char *v) {
	fprintf(f, "%s ", k);
	for (; *v; v++) fputc((unsigned char)*v < 32 ? ' ' : *v, f);
	fputc('\n', f);
}
static int pk_begin(sd_bus_message *m, void *u, sd_bus_error *e) {
	const char *from = sd_bus_message_get_sender(m), *action, *msg, *icon, *cookie, *k, *v;
	if (!from || strcmp(from, s.pk_owner)) return sd_bus_error_set(e, PK ".Error.NotAuthorized", "Not polkitd");
	if (s.nreq == 8) return sd_bus_error_set(e, PK ".Error.Failed", "Too many requests");
	char *text = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&text, &len);
	if (!f) return -ENOMEM;
	int r = sd_bus_message_read(m, "sss", &action, &msg, &icon);
	if (r >= 0) { put(f, "message", msg); put(f, "action", action); r = sd_bus_message_enter_container(m, 'a', "{ss}"); }
	while (r >= 0 && (r = sd_bus_message_read(m, "{ss}", &k, &v)) > 0) if (!strcmp(k, "command_line")) put(f, "command", v);
	if (r >= 0) r = sd_bus_message_exit_container(m);
	if (r >= 0) r = sd_bus_message_read(m, "s", &cookie);
	if (r >= 0) { put(f, "cookie", cookie); r = sd_bus_message_enter_container(m, 'a', "(sa{sv})"); }
	uid_t uids[16];
	int n = 0;
	while (r >= 0 && (r = sd_bus_message_enter_container(m, 'r', "sa{sv}")) > 0) {
		const char *kind;
		sd_bus_message_read(m, "s", &kind);
		sd_bus_message_enter_container(m, 'a', "{sv}");
		while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
			uint32_t id;
			sd_bus_message_read(m, "s", &k);
			if (!strcmp(kind, "unix-user") && !strcmp(k, "uid") && sd_bus_message_read(m, "v", "u", &id) >= 0) {
				if (n < 16) uids[n++] = id;
			} else sd_bus_message_skip(m, "v");
			sd_bus_message_exit_container(m);
		}
		sd_bus_message_exit_container(m);
		r = sd_bus_message_exit_container(m);
	}
	/* yourself first, when you are one of the administrators */
	for (int pass = 0; pass < 2; pass++) for (int i = 0; i < n; i++) {
		if ((uids[i] == getuid()) != !pass) continue;
		struct passwd *pw = getpwuid(uids[i]);
		if (pw) put(f, "user", pw->pw_name);
	}
	fclose(f);
	if (r < 0 || !n) { free(text); return r < 0 ? r : sd_bus_error_set(e, PK ".Error.Failed", "No user to ask"); }
	s.req[s.nreq++] = (struct req){ sd_bus_message_ref(m), strdup(cookie), text };
	auth_start();
	return 1; /* answered when the window closes */
}
static int pk_cancel(sd_bus_message *m, void *u, sd_bus_error *e) {
	const char *from = sd_bus_message_get_sender(m), *cookie;
	if (!from || strcmp(from, s.pk_owner)) return sd_bus_error_set(e, PK ".Error.NotAuthorized", "Not polkitd");
	int r = sd_bus_message_read(m, "s", &cookie);
	if (r < 0) return r;
	for (int i = 0; i < s.nreq; i++) if (!strcmp(s.req[i].cookie, cookie)) {
		if (i == 0 && s.auth_pid > 0) kill(s.auth_pid, SIGTERM); /* auth_done() answers */
		else {
			sd_bus_reply_method_errorf(s.req[i].m, PK ".Error.Cancelled", "Cancelled");
			req_free(i);
		}
		break;
	}
	return sd_bus_reply_method_return(m, "");
}
static const sd_bus_vtable agent_vt[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("BeginAuthentication", "sssa{ss}sa(sa{sv})", "", pk_begin, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("CancelAuthentication", "s", "", pk_cancel, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END
};
static int pk_registered(sd_bus_message *m, void *u, sd_bus_error *e) {
	const sd_bus_error *err = sd_bus_message_get_error(m);
	const char *from = sd_bus_message_get_sender(m);
	if (err) {
		/* our own first call may start polkitd: its new name makes us register twice */
		if (!s.pk_ok) fprintf(stderr, "xde-bar: polkit agent: %s\n", err->message ? err->message : err->name);
		return 0;
	}
	s.pk_ok = true;
	snprintf(s.pk_owner, sizeof(s.pk_owner), "%s", from ? from : "");
	return 0;
}
static void pk_register(void) {
	const char *loc = setlocale(LC_MESSAGES, "");
	sd_bus_call_method_async(s.sys, NULL, PK, "/org/freedesktop/PolicyKit1/Authority", PK ".Authority",
		"RegisterAuthenticationAgent", pk_registered, NULL, "(sa{sv})ss",
		"unix-session", 1, "session-id", "s", s.sess, loc ? loc : "C", AGENT);
}
/* polkitd restarted (package update): tell the new one about us */
static int pk_owner_changed(sd_bus_message *m, void *u, sd_bus_error *e) {
	const char *name, *old, *now;
	if (sd_bus_message_read(m, "sss", &name, &old, &now) < 0) return 0;
	s.pk_ok = false;
	snprintf(s.pk_owner, sizeof(s.pk_owner), "%s", now);
	if (*now) pk_register();
	return 0;
}

/* ---------- media keys: MPRIS ---------- */

static void media_send(void) {
	struct player *best = NULL;
	for (int i = 0; i < s.npl; i++) {
		struct player *p = &s.pl[i];
		if (!best || p->state > best->state ||
				(p->state == best->state && !strcmp(p->name, s.last_player))) best = p;
	}
	if (!best) return;
	snprintf(s.last_player, sizeof(s.last_player), "%s", best->name);
	sd_bus_call_method_async(s.user, NULL, best->name, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player",
		s.media_cmd, ignore, NULL, "");
}
static int media_status(sd_bus_message *m, void *u, sd_bus_error *e) {
	struct player *p = u;
	const char *st = NULL;
	if (!sd_bus_message_is_method_error(m, NULL) && sd_bus_message_read(m, "v", "s", &st) >= 0 && st)
		p->state = !strcmp(st, "Playing") ? 3 : !strcmp(st, "Paused") ? 2 : 1;
	if (--s.waiting == 0) media_send();
	return 0;
}
static int media_names(sd_bus_message *m, void *u, sd_bus_error *e) {
	const char *n;
	s.npl = s.waiting = 0;
	if (sd_bus_message_is_method_error(m, NULL) || sd_bus_message_enter_container(m, 'a', "s") < 0) return 0;
	while (sd_bus_message_read(m, "s", &n) > 0)
		if (!strncmp(n, "org.mpris.MediaPlayer2.", 23) && s.npl < 8) {
			snprintf(s.pl[s.npl].name, sizeof(s.pl[0].name), "%s", n);
			s.pl[s.npl++].state = 0;
		}
	for (int i = 0; i < s.npl; i++) {
		sd_bus_message *q = NULL;
		if (sd_bus_message_new_method_call(s.user, &q, s.pl[i].name, "/org/mpris/MediaPlayer2",
				"org.freedesktop.DBus.Properties", "Get") >= 0 &&
				sd_bus_message_append(q, "ss", "org.mpris.MediaPlayer2.Player", "PlaybackStatus") >= 0 &&
				/* a hung player must not eat the key */
				sd_bus_call_async(s.user, NULL, q, media_status, &s.pl[i], 500000) >= 0) s.waiting++;
		sd_bus_message_unref(q);
	}
	return 0;
}

/* ---------- laptop backlight ---------- */

static long num(const char *dir, const char *dev, const char *f) {
	char p[700], v[32] = "";
	snprintf(p, sizeof(p), "%s/%s/%s", dir, dev, f);
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	ssize_t n = read(fd, v, sizeof(v) - 1);
	close(fd);
	return n > 0 ? atol(v) : -1;
}
static void bright(int d) {
	const char *dir = "/sys/class/backlight";
	DIR *dd = opendir(dir);
	if (!dd) return;
	struct dirent *e;
	char dev[256] = "";
	while ((e = readdir(dd))) if (e->d_name[0] != '.' && !dev[0]) snprintf(dev, sizeof(dev), "%s", e->d_name);
	closedir(dd);
	long max = dev[0] ? num(dir, dev, "max_brightness") : -1, cur = dev[0] ? num(dir, dev, "brightness") : -1;
	if (max <= 0 || cur < 0) return;
	long pct = (cur * 100 + max / 2) / max + d * 5;
	pct = pct < 5 ? 5 : pct > 100 ? 100 : pct; /* never fully dark */
	sd_bus_call_method_async(s.sys, NULL, LOGIN1, "/org/freedesktop/login1/session/auto", LOGIN1 ".Session",
		"SetBrightness", ignore, NULL, "ssu", "backlight", dev, (uint32_t)(max * pct / 100));
	char msg[32];
	snprintf(msg, sizeof(msg), "osd bright %ld", pct);
	qs_command(msg);
}

/* ---------- commands from the compositor ---------- */

static void open_files(void) {
	const char *env = getenv("XDE_FILES");
	struct app a;
	if (env && *env) app_shell(env, false, NULL);
	else if (app_default("inode/directory", &a)) { app_launch(&a, getenv("HOME")); app_clear(&a); }
	else app_shell("xplora || xdg-open .", false, NULL);
}
bool session_command(const char *cmd) {
	if (!strncmp(cmd, "media ", 6)) {
		if (!s.user || s.waiting) return true;
		snprintf(s.media_cmd, sizeof(s.media_cmd), "%s", cmd + 6);
		sd_bus_call_method_async(s.user, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus",
			"org.freedesktop.DBus", "ListNames", media_names, NULL, "");
	} else if (!strcmp(cmd, "bright up")) { if (s.sys) bright(1); }
	else if (!strcmp(cmd, "bright down")) { if (s.sys) bright(-1); }
	else if (!strcmp(cmd, "files")) open_files();
	else return false;
	return true;
}

/* ---------- start ---------- */

void session_init(void) {
	s.user = notify_bus();
	s.sys = net_bus();
	if (s.user) {
		sd_bus_add_object_vtable(s.user, NULL, "/ScreenSaver", "org.freedesktop.ScreenSaver", saver_vt, NULL);
		sd_bus_add_object_vtable(s.user, NULL, "/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver", saver_vt, NULL);
		sd_bus_add_object_vtable(s.user, NULL, "/org/freedesktop/PowerManagement/Inhibit",
			"org.freedesktop.PowerManagement.Inhibit", pm_vt, NULL);
		sd_bus_request_name_async(s.user, NULL, "org.freedesktop.ScreenSaver", 0, ignore, NULL);
		sd_bus_request_name_async(s.user, NULL, "org.freedesktop.PowerManagement.Inhibit", 0, ignore, NULL);
	}
	if (s.sys) {
		hold_sleep();
		sd_bus_match_signal_async(s.sys, NULL, LOGIN1, "/org/freedesktop/login1", LOGIN1 ".Manager",
			"PrepareForSleep", on_sleep, ignore, NULL);
		char *id = NULL, *path = NULL;
		const char *env = getenv("XDG_SESSION_ID");
		if (env && *env) id = strdup(env);
		else if (sd_pid_get_session(0, &id) < 0 && sd_uid_get_display(getuid(), &id) < 0) id = NULL;
		if (id) {
			snprintf(s.sess, sizeof(s.sess), "%s", id);
			if (sd_bus_path_encode("/org/freedesktop/login1/session", id, &path) >= 0)
				sd_bus_match_signal_async(s.sys, NULL, LOGIN1, path, LOGIN1 ".Session", "Lock", on_lock, ignore, NULL);
			free(path);
			sd_bus_add_object_vtable(s.sys, NULL, AGENT, PK ".AuthenticationAgent", agent_vt, NULL);
			pk_register();
			sd_bus_add_match_async(s.sys, NULL, "type='signal',sender='org.freedesktop.DBus',"
				"member='NameOwnerChanged',arg0='" PK "'", pk_owner_changed, ignore, NULL);
			free(id);
		}
	}
	/* once per login: not again when the shell restarts after a crash */
	if (getenv("XDE_LOGIN")) {
		unsetenv("XDE_LOGIN");
		autostart_run();
	}
}
void session_pollfds(struct pollfd *p) {
	p[0] = (struct pollfd){ .fd = s.ready_fd, .events = POLLIN };
	p[1] = (struct pollfd){ .fd = s.auth_fd, .events = POLLIN };
}
void session_dispatch(struct pollfd *p) {
	if (s.ready_fd >= 0 && p[0].fd == s.ready_fd && p[0].revents) let_sleep();
	if (s.auth_fd >= 0 && p[1].fd == s.auth_fd && p[1].revents) auth_done();
}
void session_dump(FILE *f) {
	fprintf(f, "session\tsleep=%d\tawake=%d\tpolkit=%s\tauth=%d\tsess=%s\n", s.sleep_fd >= 0, s.nawake,
		s.pk_owner[0] ? s.pk_owner : "-", s.auth_pid > 0, s.sess);
}
