/* Settings > About: the version, the project, this session and this computer, and
 * the update. The work is done by xde-update, which writes to a file; here we only
 * show that file while it grows. Closing Settings in the middle stops nothing, and
 * opening it again finds the update where it is. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include "../common/apps.h"
#include "../common/look.h"
#include "ui.h"

#define GITHUB "https://github.com/Kxinha/XploraDE"
#define GITLAB "https://gitlab.com/kxinha/XploraDE"

enum { H_CHECK = H_ABOUT, H_INSTALL, H_NOTNOW, H_RESTART, H_SIGNOUT, H_LINK /* +i */ };

static const char *links[][3] = {
	{ "Source code", "github.com/Kxinha/XploraDE", GITHUB },
	{ "Mirror", "gitlab.com/kxinha/XploraDE", GITLAB },
	{ "Report a problem", "github.com/Kxinha/XploraDE/issues", GITHUB "/issues" },
};
#define NLINK ((int)(sizeof(links) / sizeof(links[0])))

#define LOG_ROWS 14
#define LOG_ROW 17
#define MAXINFO 32
enum { U_IDLE, U_CHECK, U_CURRENT, U_AVAIL, U_INSTALL, U_DONE, U_FAIL };

static struct {
	bool loaded;
	struct { char k[32], v[256]; } info[MAXINFO];
	int ninfo, session;     /* rows, how many of them are about the session */
	bool stale;             /* installed programs are newer than the running desktop */
	double age;             /* seconds the desktop is running, 0 = unknown */
	/* the update */
	int state;
	bool busy;
	char log[32768];        /* what the user sees */
	int len;
	char line[512];         /* being read */
	int nline;
	char version[32], size[32], error[256];
	long offset;
	pid_t pid;
	int64_t started;
} A;

/* ---------- facts ---------- */

static bool first_line(const char *path, char *out, size_t n) {
	out[0] = 0;
	FILE *f = fopen(path, "r");
	if (!f) return false;
	if (fgets(out, n, f)) out[strcspn(out, "\n")] = 0;
	fclose(f);
	return out[0] != 0;
}
/* value of "key<sep> value" in a file like /proc/cpuinfo or os-release */
static bool field(const char *path, const char *key, char *out, size_t n) {
	char line[512];
	size_t kl = strlen(key);
	out[0] = 0;
	FILE *f = fopen(path, "r");
	if (!f) return false;
	while (!out[0] && fgets(line, sizeof(line), f)) {
		if (strncmp(line, key, kl)) continue;
		char *v = line + kl;
		v += strspn(v, " \t");
		if (*v != ':' && *v != '=') continue;
		v += 1 + strspn(v + 1, " \t\"");
		v[strcspn(v, "\"\n")] = 0;
		snprintf(out, n, "%s", v);
	}
	fclose(f);
	return out[0] != 0;
}
static long kb(const char *path, const char *key) {
	char v[64];
	return field(path, key, v, sizeof(v)) ? atol(v) : 0;
}
__attribute__((format(printf, 2, 3)))
static void add(const char *k, const char *fmt, ...) {
	if (A.ninfo == MAXINFO) return;
	va_list ap;
	va_start(ap, fmt);
	snprintf(A.info[A.ninfo].k, sizeof(A.info[0].k), "%s", k);
	vsnprintf(A.info[A.ninfo++].v, sizeof(A.info[0].v), fmt, ap);
	va_end(ap);
}
static const char *span(double s, char *out, size_t n) {
	int m = (int)(s / 60), d = m / 1440, h = m / 60 % 24;
	if (d) snprintf(out, n, "%d day%s %d h", d, d > 1 ? "s" : "", h);
	else if (h) snprintf(out, n, "%d h %d min", h, m % 60);
	else snprintf(out, n, "%d min", m);
	return out;
}

/* names of a PCI device out of the list every distro ships */
static bool pci_name(unsigned ven, unsigned dev, char *out, size_t n) {
	const char *files[] = { "/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids" };
	FILE *f = fopen(files[0], "r");
	if (!f) f = fopen(files[1], "r");
	if (!f) return false;
	char line[512], v[8], d[8];
	snprintf(v, sizeof(v), "%04x ", ven);
	snprintf(d, sizeof(d), "\t%04x ", dev);
	bool in = false, ok = false;
	while (!ok && fgets(line, sizeof(line), f)) {
		if (line[0] != '\t' && line[0] != '#') {
			if (in) break;
			in = !strncmp(line, v, 5);
		} else if (in && !strncmp(line, d, 6)) {
			char *s = line + 7, *b = strchr(s, '['), *e = b ? strchr(b, ']') : NULL;
			s[strcspn(s, "\n")] = 0;
			if (e) { s = b + 1; *e = 0; } /* "GA104 [GeForce RTX 3060 Ti]": the name people know */
			snprintf(out, n, "%s", s);
			ok = true;
		}
	}
	fclose(f);
	return ok;
}
static void graphics(void) {
	DIR *dir = opendir("/sys/class/drm");
	if (!dir) return;
	struct dirent *e;
	while ((e = readdir(dir))) {
		char p[320], s[64], link[256], name[128], ver[64];
		if (strncmp(e->d_name, "card", 4) || strchr(e->d_name, '-')) continue;
		snprintf(p, sizeof(p), "/sys/class/drm/%s/device/vendor", e->d_name);
		if (!first_line(p, s, sizeof(s))) continue;
		unsigned ven = strtoul(s, NULL, 16);
		snprintf(p, sizeof(p), "/sys/class/drm/%s/device/device", e->d_name);
		first_line(p, s, sizeof(s));
		unsigned dev = strtoul(s, NULL, 16);
		snprintf(p, sizeof(p), "/sys/class/drm/%s/device/driver", e->d_name);
		ssize_t l = readlink(p, link, sizeof(link) - 1);
		link[l > 0 ? l : 0] = 0;
		const char *drv = strrchr(link, '/') ? strrchr(link, '/') + 1 : "no driver";
		const char *maker = ven == 0x10de ? "NVIDIA " : ven == 0x1002 ? "AMD " : ven == 0x8086 ? "Intel " : "";
		if (!pci_name(ven, dev, name, sizeof(name))) snprintf(name, sizeof(name), "%04x:%04x", ven, dev);
		snprintf(p, sizeof(p), "/sys/module/%s/version", drv);
		first_line(p, ver, sizeof(ver));
		add("Graphics", "%s%s  (%s%s%s)", maker, name, drv, ver[0] ? " " : "", ver);
	}
	closedir(dir);
}
/* memory only this process uses plus its share of the rest, MB */
static double pss(pid_t pid) {
	char p[64];
	snprintf(p, sizeof(p), "/proc/%d/smaps_rollup", (int)pid);
	return kb(p, "Pss") / 1024.0;
}
/* seconds since the process started */
static double age_of(pid_t pid) {
	char p[64], s[1024], up[64];
	unsigned long long start = 0;
	snprintf(p, sizeof(p), "/proc/%d/stat", (int)pid);
	if (!first_line(p, s, sizeof(s)) || !first_line("/proc/uptime", up, sizeof(up))) return 0;
	char *f = strrchr(s, ')'); /* the name may have spaces */
	if (!f || sscanf(f + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &start) != 1) return 0;
	return atof(up) - (double)start / sysconf(_SC_CLK_TCK);
}
static pid_t find_process(const char *want) {
	DIR *dir = opendir("/proc");
	struct dirent *e;
	pid_t found = 0;
	while (dir && !found && (e = readdir(dir))) {
		char p[320], comm[32];
		struct stat st;
		if (!isdigit((unsigned char)e->d_name[0])) continue;
		snprintf(p, sizeof(p), "/proc/%s/comm", e->d_name);
		if (first_line(p, comm, sizeof(comm)) && !strcmp(comm, want) && stat(p, &st) == 0 && st.st_uid == getuid())
			found = atoi(e->d_name);
	}
	if (dir) closedir(dir);
	return found;
}

static void load_info(void) {
	char a[256], b[256], c[64];
	struct utsname u;
	A.ninfo = 0;
	/* the session */
	const char *ps = getenv("XDE_PID");
	pid_t xde = ps ? atoi(ps) : 0, bar = find_process("xde-bar");
	add("Compositor", "xde " XDE_VERSION ", wlroots " XDE_WLROOTS ", Wayland");
	if (xde) {
		double mx = pss(xde), mb = bar ? pss(bar) : 0;
		if (mx > 0) add("Memory it uses", "%.0f MB  (compositor %.0f, taskbar and desktop %.0f)", mx + mb, mx, mb);
		char p[64];
		A.age = age_of(xde);
		if (A.age > 0) add("Running for", "%s", span(A.age, c, sizeof(c)));
		snprintf(p, sizeof(p), "/proc/%d/exe", (int)xde);
		ssize_t l = readlink(p, a, sizeof(a) - 1);
		a[l > 0 ? l : 0] = 0;
		A.stale = strstr(a, " (deleted)") != NULL;
	}
	for (int i = 0; ui_display(i, a, sizeof(a), b, sizeof(b)); i++) add(a, "%s", b);
	A.session = A.ninfo;
	/* the computer */
	if (field("/etc/os-release", "PRETTY_NAME", a, sizeof(a))) add("Operating system", "%s", a);
	if (uname(&u) == 0) {
		add("Kernel", "%s %s  (%s)", u.sysname, u.release, u.machine);
		add("Kernel build", "%s", u.version);
		add("Computer name", "%s", u.nodename);
	}
	first_line("/sys/class/dmi/id/board_vendor", a, sizeof(a));
	first_line("/sys/class/dmi/id/board_name", b, sizeof(b));
	if (a[0] || b[0]) add("Motherboard", "%s %s", a, b);
	first_line("/sys/class/dmi/id/bios_version", a, sizeof(a));
	first_line("/sys/class/dmi/id/bios_date", b, sizeof(b));
	if (a[0]) add("Firmware", "%s  (%s)", a, b);
	if (field("/proc/cpuinfo", "model name", a, sizeof(a))) {
		long threads = sysconf(_SC_NPROCESSORS_ONLN);
		int cores = field("/proc/cpuinfo", "cpu cores", c, sizeof(c)) ? atoi(c) : 0;
		if (cores) add("Processor", "%s  (%d cores, %ld threads)", a, cores, threads);
		else add("Processor", "%s  (%ld threads)", a, threads);
	}
	double total = kb("/proc/meminfo", "MemTotal") / 1048576.0, avail = kb("/proc/meminfo", "MemAvailable") / 1048576.0;
	add("Memory", "%.1f GB, %.1f GB in use", total, total - avail);
	double st = kb("/proc/meminfo", "SwapTotal") / 1048576.0, sf = kb("/proc/meminfo", "SwapFree") / 1048576.0;
	if (st > 0) add("Swap", "%.1f GB, %.1f GB in use", st, st - sf);
	graphics();
	if (first_line("/proc/uptime", a, sizeof(a))) add("On for", "%s", span(atof(a), c, sizeof(c)));
}

/* ---------- the update ---------- */

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static void log_path(char *out, size_t n) {
	const char *s = getenv("XDG_STATE_HOME"), *h = getenv("HOME");
	if (s && *s) snprintf(out, n, "%s/xplora-de/update.log", s);
	else snprintf(out, n, "%s/.local/state/xplora-de/update.log", h ? h : "");
}
static void log_reset(void) {
	A.state = U_IDLE;
	A.busy = false;
	A.len = A.nline = 0;
	A.offset = 0;
	A.pid = 0;
	A.version[0] = A.size[0] = A.error[0] = 0;
}
/* one finished line: "@..." is for us, the rest is for the user */
static void log_line(void) {
	char *l = A.line;
	l[A.nline] = 0;
	A.nline = 0;
	if (*l == '@') {
		int code = 0;
		if (sscanf(l, "@pid %d", &code) == 1) A.pid = code;
		else if (sscanf(l, "@available %31s %31[^\n]", A.version, A.size) >= 1) A.state = U_AVAIL;
		else if (sscanf(l, "@installing %31s", A.version) == 1) A.state = U_INSTALL;
		else if (sscanf(l, "@done %31s", A.version) == 1) A.state = U_DONE;
		else if (!strcmp(l, "@current")) A.state = U_CURRENT;
		else if (sscanf(l, "@source %31s", A.version) == 1)
			A.state = U_FAIL, snprintf(A.error, sizeof(A.error), "Xplora DE %s is out, but this copy was built from source.", A.version);
		else if (sscanf(l, "@exit %d", &code) == 1) {
			A.busy = false;
			if (code != 0 && code != 10) A.state = U_FAIL;
		}
		return;
	}
	if (!strncmp(l, "ERROR: ", 7)) {
		snprintf(A.error, sizeof(A.error), "%s", l + 7);
		if (A.error[0]) A.error[0] = toupper((unsigned char)A.error[0]);
	}
	int n = strlen(l);
	if (A.len + n + 2 > (int)sizeof(A.log)) { /* full: the older half goes */
		char *cut = memchr(A.log + A.len / 2, '\n', A.len - A.len / 2);
		int off = cut ? cut + 1 - A.log : A.len;
		memmove(A.log, A.log + off, A.len - off);
		A.len -= off;
	}
	memcpy(A.log + A.len, l, n);
	A.len += n;
	A.log[A.len++] = '\n';
	A.log[A.len] = 0;
}
static bool log_read(void) {
	char path[512], buf[4096];
	log_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) return false;
	bool any = false;
	static bool esc;
	size_t n;
	fseek(f, A.offset, SEEK_SET);
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
		any = true;
		A.offset += n;
		for (size_t i = 0; i < n; i++) {
			unsigned char ch = buf[i];
			if (esc) { if (isalpha(ch)) esc = false; }  /* colors of the package manager */
			else if (ch == 27) esc = true;
			else if (ch == '\r') { if (i + 1 < n && buf[i + 1] != '\n') A.nline = 0; }
			else if (ch == '\n') log_line();
			else if (ch >= ' ' && A.nline < (int)sizeof(A.line) - 1) A.line[A.nline++] = ch;
		}
	}
	fclose(f);
	return any;
}

/* Is the updater of this log still at work? Its number is not enough: after a restart
 * another program can have it, and so does a dead one nobody asked about (no command line). */
static bool at_work(pid_t pid) {
	char p[64], s[512];
	snprintf(p, sizeof(p), "/proc/%d/cmdline", (int)pid);
	FILE *f = pid > 0 ? fopen(p, "r") : NULL;
	size_t n = f ? fread(s, 1, sizeof(s) - 1, f) : 0;
	if (f) fclose(f);
	for (size_t i = 0; i < n; i++) if (!s[i]) s[i] = ' ';
	s[n] = 0;
	return strstr(s, "xde-update") != NULL;
}

bool about_busy(void) { return A.busy; }
bool about_tick(void) {
	if (!A.busy) return false;
	bool changed = log_read();
	if (!A.busy) return true;
	if (A.pid ? !at_work(A.pid) : now_ms() - A.started > 5000) {
		if (log_read() && !A.busy) return true; /* its last words */
		A.busy = false;
		A.state = U_FAIL;
		if (!A.error[0]) snprintf(A.error, sizeof(A.error), A.pid ? "xde-update was stopped" : "xde-update did not start");
		return true;
	}
	return changed;
}
static void run(const char *what, int state) {
	if (A.busy) return;
	char path[512], cmd[600];
	log_path(path, sizeof(path));
	unlink(path); /* what we read next is this run */
	log_reset();
	A.state = state;
	A.busy = true;
	A.started = now_ms();
	const char *prog = getenv("XDE_UPDATE");
	snprintf(cmd, sizeof(cmd), "exec %s ui %s", prog && *prog ? prog : "xde-update", what);
	app_shell(cmd, false, NULL);
}

static void load(void) {
	if (A.loaded) return;
	A.loaded = true;
	load_info();
	if (A.busy) return;
	/* an update started before this window was opened? */
	char path[512];
	struct stat st;
	log_path(path, sizeof(path));
	bool ours = stat(path, &st) == 0 && A.age > 0 && difftime(time(NULL), st.st_mtime) < A.age; /* of this session */
	log_reset();
	A.busy = true; /* until its last line says otherwise */
	if (!log_read() || !at_work(A.pid)) A.busy = false;
	if (!A.busy && !(A.state == U_DONE && (A.stale || ours))) log_reset(); /* old news */
}
void about_leave(void) { A.loaded = false; }

/* ---------- the page ---------- */

static int info_rows(struct canvas *c, int x0, int y, int cw, const char *title, int from, int to) {
	const struct ui *u = ui();
	ui_text(c, u->semi, title, x0 + 4, y + 8, x0 + cw, u->t->bar_fg);
	y += 26;
	for (int i = from; i < to; i++, y += 28) {
		if (y + 28 < 0 || y > u->h) continue;
		ui_text(c, u->font, A.info[i].k, x0 + 20, y + 14, x0 + 184, u->t->bar_fg2);
		ui_text(c, u->font, A.info[i].v, x0 + 190, y + 14, x0 + cw - 8, u->t->bar_fg);
	}
	ui_card(c, x0, y, cw, 8);
	return y + 20;
}

static int log_box(struct canvas *c, int x0, int y, int cw) {
	const struct ui *u = ui();
	int h = LOG_ROWS * LOG_ROW + 16;
	look_field(c, x0, y, cw, h, u->t, false);
	/* the last rows, like a terminal */
	const char *end = A.log + A.len, *s = end;
	int rows = 0;
	while (s > A.log && rows < LOG_ROWS) {
		s--; /* the newline of this row */
		while (s > A.log && s[-1] != '\n') s--;
		rows++;
	}
	for (int i = 0; s < end; i++) {
		char row[512];
		int n = strcspn(s, "\n");
		snprintf(row, sizeof(row), "%.*s", n, s);
		s += n + 1;
		bool bad = !strncmp(row, "ERROR", 5);
		ui_text(c, u->mono, row, x0 + 10, y + 8 + i * LOG_ROW + LOG_ROW / 2, x0 + cw - 10,
			bad ? u->t->close_hover | 0xff000000 : u->t->bar_fg);
	}
	return y + h;
}

int page_about(struct canvas *c, int x0, int y, int cw) {
	const struct ui *u = ui();
	const struct xde_theme *t = u->t;
	load();
	look_logo(c, x0 + 44, y + 40, 28, t);
	ui_text(c, u->title, "Xplora DE", x0 + 92, y + 24, x0 + cw - 190, t->bar_fg);
	ui_text(c, u->font, "Version " XDE_VERSION, x0 + 92, y + 48, x0 + cw - 190, t->bar_fg);
	ui_text(c, u->small, "A lightweight, pure Wayland desktop", x0 + 92, y + 67, x0 + cw - 190, t->bar_fg2);
	if (!A.busy && A.state != U_AVAIL && A.state != U_DONE)
		ui_button(c, x0 + cw - 170, y + 24, 160, "Check for updates", true, H_CHECK);
	y += 92;

	char head[96] = "", sub[300] = "";
	switch (A.state) {
	case U_IDLE:
		if (!A.stale) break;
		snprintf(head, sizeof(head), "An update is waiting for a restart");
		snprintf(sub, sizeof(sub), "The desktop on the screen is still the one from before it.");
		break;
	case U_CHECK: snprintf(head, sizeof(head), "Looking for a new version"); break;
	case U_CURRENT: snprintf(head, sizeof(head), "This is the newest version"); break;
	case U_AVAIL:
		snprintf(head, sizeof(head), "Xplora DE %s is available", A.version);
		snprintf(sub, sizeof(sub), "%s to download. What is new is right below.", A.size);
		break;
	case U_INSTALL:
		snprintf(head, sizeof(head), "Installing Xplora DE %s", A.version);
		snprintf(sub, sizeof(sub), "Your windows stay open. Do not turn the computer off.");
		break;
	case U_DONE:
		snprintf(head, sizeof(head), "Xplora DE %s is installed", A.version);
		snprintf(sub, sizeof(sub), "Save your work, then restart to use it. Signing out and in again is enough too.");
		break;
	case U_FAIL:
		snprintf(head, sizeof(head), A.version[0] ? "The update did not finish" : "Could not look for updates");
		snprintf(sub, sizeof(sub), "%s", A.error[0] ? A.error : "The reason is in the log below.");
		break;
	}
	if (head[0]) {
		int bx = x0 + cw - 10;
		if (A.state == U_AVAIL && !A.busy) {
			ui_button(c, bx -= 110, y + 4, 110, "Install now", true, H_INSTALL);
			ui_button(c, bx -= 98, y + 4, 90, "Not now", false, H_NOTNOW);
		} else if (A.state == U_DONE || A.state == U_IDLE) {
			ui_button(c, bx -= 110, y + 4, 110, "Restart now", true, H_RESTART);
			ui_button(c, bx -= 98, y + 4, 90, "Sign out", false, H_SIGNOUT);
		}
		ui_text(c, u->semi, head, x0 + 4, y + (sub[0] ? 10 : 20), bx - 8, t->bar_fg);
		if (sub[0]) ui_text(c, u->small, sub, x0 + 4, y + 30, bx - 8, t->bar_fg2);
		y += 46;
		if (A.state != U_IDLE) y = log_box(c, x0, y, cw) + 8;
	}
	ui_card(c, x0, y, cw, 4);
	y += 16;

	ui_text(c, u->semi, "The project", x0 + 4, y + 8, x0 + cw, t->bar_fg);
	y += 26;
	ui_text(c, u->font, "Author", x0 + 20, y + 14, x0 + 184, t->bar_fg2);
	ui_text(c, u->font, "Kxinha", x0 + 190, y + 14, x0 + cw, t->bar_fg);
	y += 28;
	ui_text(c, u->font, "License", x0 + 20, y + 14, x0 + 184, t->bar_fg2);
	ui_text(c, u->font, "MIT, free and open source", x0 + 190, y + 14, x0 + cw, t->bar_fg);
	y += 28;
	for (int i = 0; i < NLINK; i++, y += 28) {
		int w = paint_text_width(u->font, links[i][1]);
		ui_text(c, u->font, links[i][0], x0 + 20, y + 14, x0 + 184, t->bar_fg2);
		ui_text(c, u->font, links[i][1], x0 + 190, y + 14, x0 + cw, t->link);
		if (u->hover == H_LINK + i || t->link == t->accent)
			paint_fill(c, x0 + 190, y + 22, w, 1, premul(t->link, u->hover == H_LINK + i ? 1 : 0.4f));
		ui_hit(x0 + 186, y, w + 8, 28, H_LINK + i);
	}
	ui_card(c, x0, y, cw, 8);
	y += 20;
	y = info_rows(c, x0, y, cw, "This session", 0, A.session);
	return info_rows(c, x0, y, cw, "This computer", A.session, A.ninfo);
}

void about_click(int id) {
	const char *pid = getenv("XDE_PID"), *cmd;
	if (id == H_CHECK) run("check", U_CHECK);
	else if (id == H_INSTALL) run("install", U_INSTALL);
	else if (id == H_NOTNOW) log_reset();
	else if (id == H_RESTART) {
		cmd = getenv("XDE_REBOOT_CMD");
		app_shell(cmd && *cmd ? cmd : "systemctl reboot", false, NULL);
	} else if (id == H_SIGNOUT) {
		cmd = getenv("XDE_LOGOUT_CMD");
		if (cmd && *cmd) app_shell(cmd, false, NULL);
		else if (pid && atoi(pid) > 1) kill(atoi(pid), SIGTERM);
	} else if (id >= H_LINK && id < H_LINK + NLINK) {
		char c[128];
		snprintf(c, sizeof(c), "xdg-open %s", links[id - H_LINK][2]);
		app_shell(c, false, NULL);
	}
}
