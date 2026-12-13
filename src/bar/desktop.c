/* Desktop: icons of ~/Desktop (XDG_DESKTOP_DIR) and the right click menu.
 *
 * Memory: the desktop surface itself is a 1x1 transparent buffer stretched
 * with wp_viewporter (the compositor still paints the wallpaper), so it costs
 * nothing per monitor. Icons live in one subsurface sized to the icon grid
 * on the first monitor (like Windows, icons stay on the main display); the
 * rubber band is another 1x1 buffer stretched. The menu is a TOP layer surface
 * that exists only while open. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <strings.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon.h>
#include "shell.h"
#include "viewporter-client-protocol.h"

#define CW 84            /* icon cell */
#define CH 102
#define IS 48            /* icon size */
#define MARGIN 6
#define MW 260           /* context menu */
#define MROW 34
#define MSEP 9
#define MPAD 4
#define MAXITEMS 512
#define DOUT_MAX 8

struct ditem {
	char *file;        /* name inside the desktop dir */
	char *label;       /* shown text (Name= for .desktop) */
	char *icon;        /* icon theme name */
	char *exec;        /* .desktop Exec= (NULL for files) */
	char *url;         /* .desktop Type=Link */
	bool dir, terminal, sel;
};

struct dout {
	uint32_t name;
	struct wl_output *out;
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct wp_viewport *vp;
	int w, h;
	bool configured;
};

enum { M_OPEN = 1, M_RENAME, M_DELETE, M_COPYPATH, M_NEWFOLDER, M_NEWTEXT, M_NEWLINK,
	M_REFRESH, M_SORT, M_DISPLAY, M_PERSO, M_TERMINAL };
struct mitem { int id; const char *label, *icon; };

static struct {
	char dir[PATH_MAX];
	int ifd, wd;
	struct ditem items[MAXITEMS];
	int n;
	bool sort_by_date;
	struct dout outs[DOUT_MAX];
	int nout;
	struct wl_buffer *clear, *band_px;
	/* icons on the first monitor */
	struct dout *main;
	struct wl_surface *isurf, *bsurf;
	struct wl_subsurface *isub, *bsub;
	struct wp_viewport *bvp;
	struct buf ibufs[2];
	bool iframe_pending, idirty;
	int hover, press_item, anchor;
	/* pointer */
	struct wl_surface *psurf;
	double px, py, down_x, down_y;
	bool down, banding;
	uint32_t last_click_t;
	int last_click_item;
	/* keyboard */
	bool kb;
	/* rename */
	int ren;             /* item being renamed, -1 none */
	char ren_text[256];
	bool ren_fresh;      /* first key replaces the base name */
	size_t ren_caret;    /* byte offset of the caret */
	/* menu */
	struct wl_surface *msurf;
	struct zwlr_layer_surface_v1 *mls;
	struct buf mbufs[2];
	struct mitem mi[16];
	int nmi, mhover, mw, mh, mx, my;
	bool mconfigured;
	struct dout *mout;
	struct fcft_font *font;
} D = { .hover = -1, .press_item = -1, .anchor = -1, .ren = -1, .mhover = -1, .last_click_item = -1 };

/* ---------- helpers ---------- */

static void spawn(char *const argv[], const char *cwd) {
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		if (fork() == 0) {
			if (cwd && chdir(cwd) < 0) { /* keep cwd */ }
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			execvp(argv[0], argv);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0) waitpid(pid, NULL, 0);
}

static void desktop_dir(char *out, size_t n) {
	const char *home = getenv("HOME");
	if (!home) home = "/tmp";
	snprintf(out, n, "%s/Desktop", home);
	const char *xc = getenv("XDG_CONFIG_HOME");
	char cfg[PATH_MAX], line[PATH_MAX];
	if (xc && *xc) snprintf(cfg, sizeof(cfg), "%s/user-dirs.dirs", xc);
	else snprintf(cfg, sizeof(cfg), "%s/.config/user-dirs.dirs", home);
	FILE *f = fopen(cfg, "r");
	if (f) {
		while (fgets(line, sizeof(line), f)) {
			if (strncmp(line, "XDG_DESKTOP_DIR=\"", 17)) continue;
			char *v = line + 17, *e = strchr(v, '"');
			if (e) *e = 0;
			if (!strncmp(v, "$HOME", 5)) snprintf(out, n, "%s%s", home, v + 5);
			else if (v[0] == '/') snprintf(out, n, "%s", v);
		}
		fclose(f);
	}
	/* XDG_DESKTOP_DIR=$HOME means "no desktop dir": keep a real folder instead */
	if (!strcmp(out, home)) snprintf(out, n, "%s/Desktop", home);
}

static const char *ext_icon(const char *name) {
	const char *dot = strrchr(name, '.');
	if (!dot || dot == name) return "text-x-generic;unknown";
	dot++;
	static const struct { const char *ext, *icon; } map[] = {
		{ "txt", "text-x-generic" }, { "md", "text-markdown;text-x-generic" }, { "log", "text-x-log;text-x-generic" },
		{ "png", "image-png;image-x-generic" }, { "jpg", "image-jpeg;image-x-generic" }, { "jpeg", "image-jpeg;image-x-generic" },
		{ "gif", "image-gif;image-x-generic" }, { "webp", "image-webp;image-x-generic" }, { "svg", "image-svg+xml;image-x-generic" },
		{ "mp4", "video-mp4;video-x-generic" }, { "mkv", "video-x-matroska;video-x-generic" }, { "webm", "video-webm;video-x-generic" },
		{ "mp3", "audio-mpeg;audio-x-generic" }, { "ogg", "audio-x-vorbis+ogg;audio-x-generic" }, { "flac", "audio-flac;audio-x-generic" },
		{ "wav", "audio-x-wav;audio-x-generic" }, { "pdf", "application-pdf" },
		{ "zip", "application-zip;package-x-generic" }, { "7z", "application-x-7z-compressed;package-x-generic" },
		{ "rar", "application-vnd.rar;package-x-generic" }, { "gz", "application-x-gzip;package-x-generic" },
		{ "xz", "application-x-xz;package-x-generic" }, { "zst", "application-x-zstd-compressed-tar;package-x-generic" },
		{ "tar", "application-x-tar;package-x-generic" }, { "deb", "application-x-deb;package-x-generic" },
		{ "rpm", "application-x-rpm;package-x-generic" }, { "AppImage", "application-x-executable" },
		{ "sh", "application-x-shellscript;text-x-script" }, { "py", "text-x-python;text-x-script" },
		{ "c", "text-x-csrc;text-x-generic" }, { "h", "text-x-chdr;text-x-generic" }, { "html", "text-html" },
		{ "json", "application-json;text-x-generic" }, { "doc", "x-office-document" }, { "docx", "x-office-document" },
		{ "odt", "x-office-document" }, { "xls", "x-office-spreadsheet" }, { "xlsx", "x-office-spreadsheet" },
		{ "ods", "x-office-spreadsheet" }, { "ppt", "x-office-presentation" }, { "pptx", "x-office-presentation" },
		{ "iso", "application-x-cd-image;media-optical" }, { "exe", "application-x-ms-dos-executable;application-x-executable" },
		{ "jar", "application-x-java-archive;package-x-generic" },
	};
	for (size_t i = 0; i < sizeof(map) / sizeof(*map); i++) if (!strcasecmp(dot, map[i].ext)) return map[i].icon;
	return "text-x-generic;unknown";
}

static void item_free(struct ditem *it) {
	free(it->file); free(it->label); free(it->icon); free(it->exec); free(it->url);
	memset(it, 0, sizeof(*it));
}

static void read_desktop_file(struct ditem *it, const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return;
	char line[2048];
	bool main = false;
	char *name = NULL, *type = NULL;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') { main = !strcmp(line, "[Desktop Entry]"); continue; }
		if (!main) continue;
		if (!strncmp(line, "Name=", 5) && !name) name = strdup(line + 5);
		else if (!strncmp(line, "Icon=", 5) && !it->icon) it->icon = strdup(line + 5);
		else if (!strncmp(line, "Exec=", 5) && !it->exec) it->exec = strdup(line + 5);
		else if (!strncmp(line, "URL=", 4) && !it->url) it->url = strdup(line + 4);
		else if (!strncmp(line, "Type=", 5) && !type) type = strdup(line + 5);
		else if (!strcmp(line, "Terminal=true")) it->terminal = true;
	}
	fclose(f);
	if (name) { free(it->label); it->label = name; }
	if (type && !strcmp(type, "Link") && !it->icon) it->icon = strdup("text-html");
	free(type);
}

static int item_cmp(const void *a, const void *b) {
	const struct ditem *x = a, *y = b;
	if (x->dir != y->dir) return x->dir ? -1 : 1;
	if (D.sort_by_date) {
		char p1[PATH_MAX * 2], p2[PATH_MAX * 2];
		struct stat s1, s2;
		snprintf(p1, sizeof(p1), "%s/%s", D.dir, x->file);
		snprintf(p2, sizeof(p2), "%s/%s", D.dir, y->file);
		if (!stat(p1, &s1) && !stat(p2, &s2) && s1.st_mtime != s2.st_mtime) return s1.st_mtime < s2.st_mtime ? -1 : 1;
	}
	return strcasecmp(x->label, y->label);
}

static void idraw(void);

static void load_items(void) {
	/* keep selection across reloads (by file name) */
	char *selected[MAXITEMS];
	int nsel = 0;
	for (int i = 0; i < D.n; i++) if (D.items[i].sel && nsel < MAXITEMS) selected[nsel++] = strdup(D.items[i].file);
	char ren_file[NAME_MAX + 1] = "";
	if (D.ren >= 0) snprintf(ren_file, sizeof(ren_file), "%s", D.items[D.ren].file);
	for (int i = 0; i < D.n; i++) item_free(&D.items[i]);
	D.n = 0;
	DIR *d = opendir(D.dir);
	if (d) {
		struct dirent *e;
		while ((e = readdir(d)) && D.n < MAXITEMS) {
			if (e->d_name[0] == '.') continue;
			char path[PATH_MAX * 2];
			snprintf(path, sizeof(path), "%s/%s", D.dir, e->d_name);
			struct stat st;
			if (stat(path, &st) < 0) continue;
			struct ditem *it = &D.items[D.n++];
			memset(it, 0, sizeof(*it));
			it->file = strdup(e->d_name);
			it->label = strdup(e->d_name);
			it->dir = S_ISDIR(st.st_mode);
			size_t l = strlen(e->d_name);
			if (!it->dir && l > 8 && !strcmp(e->d_name + l - 8, ".desktop")) read_desktop_file(it, path);
			if (!it->icon) it->icon = strdup(it->dir ? "folder;inode-directory" : ext_icon(e->d_name));
		}
		closedir(d);
	}
	qsort(D.items, D.n, sizeof(*D.items), item_cmp);
	D.ren = -1;
	for (int i = 0; i < D.n; i++) {
		for (int k = 0; k < nsel; k++) if (!strcmp(selected[k], D.items[i].file)) D.items[i].sel = true;
		if (ren_file[0] && !strcmp(ren_file, D.items[i].file)) D.ren = i;
	}
	for (int k = 0; k < nsel; k++) free(selected[k]);
	D.hover = -1;
	D.press_item = -1;
}

/* ---------- layout ---------- */

static int rows(void) {
	int h = D.main && D.main->h > 0 ? D.main->h : 600;
	int r = (h - 2 * MARGIN) / CH;
	return r < 1 ? 1 : r;
}
static int cols(void) { return D.n ? (D.n + rows() - 1) / rows() : 0; }
static void cell_pos(int i, int *x, int *y) {
	*x = MARGIN + (i / rows()) * CW;
	*y = MARGIN + (i % rows()) * CH;
}
static int item_at(double x, double y) {
	for (int i = 0; i < D.n; i++) {
		int cx, cy;
		cell_pos(i, &cx, &cy);
		if (x >= cx + 2 && x < cx + CW - 2 && y >= cy + 2 && y < cy + CH - 2) return i;
	}
	return -1;
}

/* ---------- drawing the icon grid ---------- */

static void iframe_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener iframe_listener = { .done = iframe_done };

/* splits s into up to 2 lines that fit width w; second line ellipsized */
static void wrap2(const char *s, int w, char *l1, char *l2, size_t n) {
	l1[0] = l2[0] = 0;
	size_t len = strlen(s);
	if (paint_text_width(D.font, s) <= w) { snprintf(l1, n, "%s", s); return; }
	/* longest prefix that fits, preferring a break at a space, dash, dot or underscore */
	size_t cut = 0, brk = 0;
	char tmp[512];
	for (size_t i = 1; i <= len && i < sizeof(tmp); i++) {
		if (((unsigned char)s[i] & 0xc0) == 0x80) continue;
		memcpy(tmp, s, i);
		tmp[i] = 0;
		if (paint_text_width(D.font, tmp) > w) break;
		cut = i;
		if (s[i - 1] == ' ' || s[i - 1] == '-' || s[i - 1] == '_' || s[i - 1] == '.') brk = i;
	}
	if (brk > cut / 2) cut = brk;
	if (!cut) cut = 1;
	snprintf(l1, n, "%.*s", (int)cut, s);
	const char *rest = s + cut;
	if (paint_text_width(D.font, rest) <= w) { snprintf(l2, n, "%s", rest); return; }
	size_t rl = strlen(rest);
	for (size_t i = rl; i > 0; i--) {
		if (((unsigned char)rest[i] & 0xc0) == 0x80) continue;
		snprintf(tmp, sizeof(tmp), "%.*s…", (int)i, rest);
		if (paint_text_width(D.font, tmp) <= w) { snprintf(l2, n, "%s", tmp); return; }
	}
}

static void text_shadow_c(struct canvas *c, const char *s, int cx, int base, int maxw) {
	int tw = paint_text_width(D.font, s);
	if (tw > maxw) tw = maxw;
	int x = cx - tw / 2;
	paint_text(c, D.font, s, x + 1, base + 1, x + maxw + 1, 0xc0000000);
	paint_text(c, D.font, s, x, base, x + maxw, 0xffffffff);
}

static void draw_item(struct canvas *c, int i, int ox, int oy) {
	struct ditem *it = &D.items[i];
	int x, y;
	cell_pos(i, &x, &y);
	x -= ox; y -= oy;
	bool hov = i == D.hover;
	if (it->sel || hov) {
		uint32_t fill = it->sel ? premul(0x5c9fd0ff, 1) : premul(0x2effffff, 1);
		paint_rrect(c, x + 2, y + 2, CW - 4, CH - 4, 4, it->sel ? premul(0x90b8dcff, 1) : premul(0x40ffffff, 1));
		paint_rrect(c, x + 3, y + 3, CW - 6, CH - 6, 3, fill);
	}
	int ix = x + (CW - IS) / 2, iy = y + 8;
	if (!icon_draw_any(c, ix, iy, IS, it->icon) && !icon_draw_any(c, ix, iy, IS, it->dir ? "folder" : "text-x-generic"))
		draw_letter_tile(c, ix + 4, iy + 4, IS - 8, it->label);
	/* shortcut arrow, like Windows, on .desktop launchers */
	if (it->exec || it->url) {
		int ax = ix, ay = iy + IS - 16;
		paint_rrect(c, ax, ay, 16, 16, 3, premul(0xf0ffffff, 1));
		paint_line(c, ax + 4, ay + 12, ax + 11, ay + 5, 1.6f, 0xff1a5fb4);
		paint_line(c, ax + 6, ay + 5, ax + 11, ay + 5, 1.6f, 0xff1a5fb4);
		paint_line(c, ax + 11, ay + 5, ax + 11, ay + 10, 1.6f, 0xff1a5fb4);
	}
	int asc = D.font ? D.font->ascent : 11, lh = asc + 4, ty = iy + IS + 6;
	if (i == D.ren) {
		/* inline rename box */
		paint_rrect(c, x + 3, ty - 2, CW - 6, lh + 6, 2, premul(0xff0078d4, 1));
		paint_fill(c, x + 4, ty - 1, CW - 8, lh + 4, premul(0xffffffff, 1));
		int tw = paint_text_width(D.font, D.ren_text), avail = CW - 14;
		int tx = tw <= avail ? x + (CW - tw) / 2 : x + 7 - (tw - avail);
		if (D.ren_fresh) {
			/* selected base name: blue highlight like Windows */
			const char *dot = it->dir ? NULL : strrchr(D.ren_text, '.');
			char base[256];
			snprintf(base, sizeof(base), "%.*s", dot && dot != D.ren_text ? (int)(dot - D.ren_text) : (int)strlen(D.ren_text), D.ren_text);
			int bw = paint_text_width(D.font, base);
			int sx = tx < x + 5 ? x + 5 : tx;
			paint_fill(c, sx, ty, bw < CW - 10 ? bw : CW - 10, lh + 2, premul(0xff0078d4, 1));
			paint_text(c, D.font, base, tx, ty + asc + 1, x + CW - 6, 0xffffffff);
			paint_text(c, D.font, D.ren_text + strlen(base), tx + bw, ty + asc + 1, x + CW - 6, 0xff000000);
		} else {
			paint_text(c, D.font, D.ren_text, tx, ty + asc + 1, x + CW - 6, 0xff000000);
			char pre[256];
			snprintf(pre, sizeof(pre), "%.*s", (int)D.ren_caret, D.ren_text);
			int cx = tx + paint_text_width(D.font, pre) + (D.ren_caret ? 1 : 0);
			if (cx > x + CW - 6) cx = x + CW - 6;
			paint_fill(c, cx, ty + 1, 1, lh, 0xff000000);
		}
		return;
	}
	char l1[256], l2[256];
	wrap2(it->label, CW - 8, l1, l2, sizeof(l1));
	text_shadow_c(c, l1, x + CW / 2, ty + asc, CW - 6);
	if (l2[0]) text_shadow_c(c, l2, x + CW / 2, ty + asc + lh, CW - 6);
}

static void idraw(void) {
	if (!D.main || !D.isurf || !D.main->configured) return;
	if (D.iframe_pending) { D.idirty = true; return; }
	int w = cols() * CW + 2 * MARGIN, h = (D.n < rows() ? D.n : rows()) * CH + 2 * MARGIN;
	if (!D.n) {
		wl_surface_attach(D.isurf, NULL, 0, 0);
		wl_surface_commit(D.isurf);
		D.idirty = false;
		return;
	}
	struct buf *x = shm_buf(D.ibufs, w, h);
	if (!x) { D.idirty = true; return; }
	struct canvas c = { x->px, w, h };
	memset(c.px, 0, (size_t)w * h * 4);
	for (int i = 0; i < D.n; i++) draw_item(&c, i, 0, 0);
	wl_surface_attach(D.isurf, x->wl, 0, 0);
	wl_surface_damage_buffer(D.isurf, 0, 0, w, h);
	/* the input region stays the parent's: clicks between icons hit the desktop */
	struct wl_region *empty = wl_compositor_create_region(b.comp);
	wl_surface_set_input_region(D.isurf, empty);
	wl_region_destroy(empty);
	struct wl_callback *cb = wl_surface_frame(D.isurf);
	wl_callback_add_listener(cb, &iframe_listener, NULL);
	D.iframe_pending = true;
	wl_surface_commit(D.isurf);
	x->busy = true;
	D.idirty = false;
}
static void iframe_done(void *data, struct wl_callback *cb, uint32_t t) {
	wl_callback_destroy(cb);
	D.iframe_pending = false;
	if (D.idirty) idraw();
}

void desktop_redraw(void) { idraw(); }

/* ---------- rubber band ---------- */

static void band_update(void) {
	if (!D.bsurf) return;
	if (!D.banding) {
		wl_surface_attach(D.bsurf, NULL, 0, 0);
		wl_surface_commit(D.bsurf);
		wl_surface_commit(D.main->surf);
		return;
	}
	int x0 = (int)(D.down_x < D.px ? D.down_x : D.px), y0 = (int)(D.down_y < D.py ? D.down_y : D.py);
	int x1 = (int)(D.down_x > D.px ? D.down_x : D.px), y1 = (int)(D.down_y > D.py ? D.down_y : D.py);
	if (x1 - x0 < 1) x1 = x0 + 1;
	if (y1 - y0 < 1) y1 = y0 + 1;
	wl_subsurface_set_position(D.bsub, x0, y0);
	wp_viewport_set_destination(D.bvp, x1 - x0, y1 - y0);
	wl_surface_attach(D.bsurf, D.band_px, 0, 0);
	wl_surface_damage_buffer(D.bsurf, 0, 0, 1, 1);
	wl_surface_commit(D.bsurf);
	wl_surface_commit(D.main->surf); /* applies the new position */
	/* select what the band touches */
	bool changed = false;
	for (int i = 0; i < D.n; i++) {
		int cx, cy;
		cell_pos(i, &cx, &cy);
		bool in = cx + 8 < x1 && cx + CW - 8 > x0 && cy + 6 < y1 && cy + CH - 6 > y0;
		if (D.items[i].sel != in) { D.items[i].sel = in; changed = true; }
	}
	if (changed) idraw();
}

/* ---------- file actions ---------- */

static void item_path(int i, char *out, size_t n) { snprintf(out, n, "%s/%s", D.dir, D.items[i].file); }

static void exec_desktop(struct ditem *it) {
	if (it->url) { char *argv[] = { "xdg-open", it->url, NULL }; spawn(argv, NULL); return; }
	/* field codes out (%f %u %i %c %k ...), %% -> % */
	size_t n = strlen(it->exec);
	char *cmd = malloc(n + 1), *o = cmd;
	if (!cmd) return;
	for (const char *p = it->exec; *p; p++) {
		if (*p == '%' && p[1]) { if (p[1] == '%') *o++ = '%'; p++; continue; }
		*o++ = *p;
	}
	*o = 0;
	const char *home = getenv("HOME");
	if (it->terminal) {
		const char *term = getenv("TERMINAL");
		if (!term) term = "foot";
		char *argv[] = { (char *)term, "-e", "/bin/sh", "-c", cmd, NULL };
		spawn(argv, home);
	} else {
		char *argv[] = { "/bin/sh", "-c", cmd, NULL };
		spawn(argv, home);
	}
	free(cmd);
}

static void open_item(int i) {
	if (i < 0 || i >= D.n) return;
	struct ditem *it = &D.items[i];
	if (it->exec || it->url) { exec_desktop(it); return; }
	char p[PATH_MAX * 2];
	item_path(i, p, sizeof(p));
	char *argv[] = { "xdg-open", p, NULL };
	spawn(argv, NULL);
}

/* freedesktop trash: ~/.local/share/Trash/{files,info}, same filesystem rename */
static bool trash_file(const char *path, const char *name) {
	const char *home = getenv("HOME"), *dh = getenv("XDG_DATA_HOME");
	char base[PATH_MAX], files[PATH_MAX + 8], info[PATH_MAX + 8];
	if (dh && *dh) snprintf(base, sizeof(base), "%s/Trash", dh);
	else snprintf(base, sizeof(base), "%s/.local/share/Trash", home ? home : "/tmp");
	snprintf(files, sizeof(files), "%s/files", base);
	snprintf(info, sizeof(info), "%s/info", base);
	char parent[PATH_MAX];
	snprintf(parent, sizeof(parent), "%s", base);
	char *sl = strrchr(parent, '/');
	if (sl) { *sl = 0; mkdir(parent, 0700); }
	mkdir(base, 0700); mkdir(files, 0700); mkdir(info, 0700);
	char tname[NAME_MAX + 16], tinfo[PATH_MAX * 2], tfile[PATH_MAX * 2];
	for (int k = 1; k < 1000; k++) {
		if (k == 1) snprintf(tname, sizeof(tname), "%s", name);
		else snprintf(tname, sizeof(tname), "%s.%d", name, k);
		snprintf(tinfo, sizeof(tinfo), "%s/%s.trashinfo", info, tname);
		int fd = open(tinfo, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (fd < 0) { if (errno == EEXIST) continue; return false; }
		char when[32];
		time_t now = time(NULL);
		struct tm tm;
		localtime_r(&now, &tm);
		strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%S", &tm);
		/* Path= is percent encoded */
		char enc[PATH_MAX * 3], *e = enc;
		for (const unsigned char *p = (const unsigned char *)path; *p && e < enc + sizeof(enc) - 4; p++) {
			if (isalnum(*p) || strchr("/-_.~", *p)) *e++ = *p;
			else e += sprintf(e, "%%%02X", *p);
		}
		*e = 0;
		dprintf(fd, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", enc, when);
		close(fd);
		snprintf(tfile, sizeof(tfile), "%s/%s", files, tname);
		if (rename(path, tfile) == 0) return true;
		unlink(tinfo);
		return false;
	}
	return false;
}

static void delete_selected(void) {
	for (int i = 0; i < D.n; i++) {
		if (!D.items[i].sel) continue;
		char p[PATH_MAX * 2];
		item_path(i, p, sizeof(p));
		if (!trash_file(p, D.items[i].file)) fprintf(stderr, "xde-bar: cannot trash %s: %s\n", p, strerror(errno));
	}
	load_items();
	idraw();
}

static int find_file(const char *name) {
	for (int i = 0; i < D.n; i++) if (!strcmp(D.items[i].file, name)) return i;
	return -1;
}

static void select_only(int i) {
	for (int k = 0; k < D.n; k++) D.items[k].sel = k == i;
	D.anchor = i;
}

static void start_rename(int i) {
	if (i < 0 || i >= D.n) return;
	D.ren = i;
	snprintf(D.ren_text, sizeof(D.ren_text), "%s", D.items[i].file);
	D.ren_fresh = true;
	D.ren_caret = strlen(D.ren_text);
	select_only(i);
	idraw();
}

static void finish_rename(bool commit) {
	if (D.ren < 0) return;
	int i = D.ren;
	D.ren = -1;
	if (commit && D.ren_text[0] && strcmp(D.ren_text, D.items[i].file) && !strchr(D.ren_text, '/') &&
			strcmp(D.ren_text, ".") && strcmp(D.ren_text, "..")) {
		char from[PATH_MAX * 2], to[PATH_MAX * 2];
		item_path(i, from, sizeof(from));
		snprintf(to, sizeof(to), "%s/%s", D.dir, D.ren_text);
		/* never overwrite: renameat2 NOREPLACE */
		if (renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE) == 0) {
			char keep[256];
			snprintf(keep, sizeof(keep), "%s", D.ren_text);
			load_items();
			int k = find_file(keep);
			if (k >= 0) select_only(k);
		} else fprintf(stderr, "xde-bar: rename failed: %s\n", strerror(errno));
	}
	idraw();
}

/* "New folder", "New folder (2)", ... */
static void unique_name(const char *base, const char *ext, char *out, size_t n) {
	for (int k = 1; k < 10000; k++) {
		if (k == 1) snprintf(out, n, "%s%s", base, ext);
		else snprintf(out, n, "%s (%d)%s", base, k, ext);
		char p[PATH_MAX * 2];
		snprintf(p, sizeof(p), "%s/%s", D.dir, out);
		struct stat st;
		if (lstat(p, &st) < 0) return;
	}
}

static void create_new(bool folder) {
	char name[256], p[PATH_MAX * 2];
	unique_name(folder ? "New folder" : "New Text Document", folder ? "" : ".txt", name, sizeof(name));
	snprintf(p, sizeof(p), "%s/%s", D.dir, name);
	if (folder) { if (mkdir(p, 0755) < 0) return; }
	else {
		int fd = open(p, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd < 0) return;
		close(fd);
	}
	load_items();
	start_rename(find_file(name));
}

/* Start menu pick mode calls this with the chosen app */
static void make_shortcut(const char *desktop_path, const char *name) {
	FILE *in = fopen(desktop_path, "r");
	if (!in) return;
	const char *slash = strrchr(desktop_path, '/');
	char fname[256], p[PATH_MAX * 2];
	char base[200];
	snprintf(base, sizeof(base), "%s", slash ? slash + 1 : desktop_path);
	char *dot = strstr(base, ".desktop");
	if (dot) *dot = 0;
	unique_name(base, ".desktop", fname, sizeof(fname));
	snprintf(p, sizeof(p), "%s/%s", D.dir, fname);
	int fd = open(p, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0755);
	if (fd < 0) { fclose(in); return; }
	char buf[4096];
	size_t k;
	while ((k = fread(buf, 1, sizeof(buf), in)) > 0) if (write(fd, buf, k) != (ssize_t)k) break;
	close(fd);
	fclose(in);
	(void)name;
	load_items();
	select_only(find_file(fname));
	idraw();
}

/* Start menu "Add to Desktop" */
void desktop_add_shortcut(const char *desktop_path) { if (D.dir[0]) make_shortcut(desktop_path, NULL); }

static void copy_path(int i) {
	char p[PATH_MAX * 2];
	item_path(i, p, sizeof(p));
	int fds[2];
	if (pipe(fds) < 0) return;
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		dup2(fds[0], 0);
		close(fds[0]); close(fds[1]);
		execlp("wl-copy", "wl-copy", (char *)NULL);
		_exit(127);
	}
	close(fds[0]);
	if (write(fds[1], p, strlen(p)) < 0) { /* nothing */ }
	close(fds[1]);
	(void)pid; /* SIGCHLD is ignored by the bar: no zombie */
}

/* ---------- context menu ---------- */

static void mframe_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener mframe_listener = { .done = mframe_done };
static bool mframe_pending, mdirty;

static int mitem_y(int k) {
	int y = MPAD;
	for (int i = 0; i < k; i++) y += D.mi[i].id ? MROW : MSEP;
	return y;
}
static int mitem_at(double x, double y) {
	if (x < 0 || x >= D.mw) return -1;
	for (int i = 0; i < D.nmi; i++) {
		int y0 = mitem_y(i), h = D.mi[i].id ? MROW : MSEP;
		if (y >= y0 && y < y0 + h) return D.mi[i].id ? i : -1;
	}
	return -1;
}

static void mdraw(void) {
	if (!D.msurf || !D.mconfigured) return;
	if (mframe_pending) { mdirty = true; return; }
	struct buf *x = shm_buf(D.mbufs, D.mw, D.mh);
	if (!x) { mdirty = true; return; }
	struct canvas c = { x->px, D.mw, D.mh };
	const struct xde_theme *th = &b.theme;
	memset(c.px, 0, (size_t)D.mw * D.mh * 4);
	paint_rrect(&c, 0, 0, D.mw, D.mh, 8, th->menu_border);
	paint_rrect(&c, 1, 1, D.mw - 2, D.mh - 2, 7, th->menu_bg);
	int asc = D.font ? D.font->ascent : 10;
	for (int i = 0; i < D.nmi; i++) {
		int y = mitem_y(i);
		if (!D.mi[i].id) {
			paint_fill(&c, MPAD + 8, y + MSEP / 2, D.mw - 2 * MPAD - 16, 1, premul(th->menu_border, 1));
			continue;
		}
		if (i == D.mhover) paint_rrect(&c, MPAD, y + 2, D.mw - 2 * MPAD, MROW - 4, 4, th->menu_sel);
		if (D.mi[i].icon) icon_draw_any(&c, 14, y + (MROW - 16) / 2, 16, D.mi[i].icon);
		paint_text(&c, D.font, D.mi[i].label, 42, y + MROW / 2 + asc / 2 - 1, D.mw - 12, th->bar_fg);
	}
	wl_surface_attach(D.msurf, x->wl, 0, 0);
	wl_surface_damage_buffer(D.msurf, 0, 0, D.mw, D.mh);
	struct wl_callback *cb = wl_surface_frame(D.msurf);
	wl_callback_add_listener(cb, &mframe_listener, NULL);
	mframe_pending = true;
	wl_surface_commit(D.msurf);
	x->busy = true;
	mdirty = false;
}
static void mframe_done(void *data, struct wl_callback *cb, uint32_t t) {
	wl_callback_destroy(cb);
	mframe_pending = false;
	if (mdirty) mdraw();
}

static void mls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial, uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(s, serial);
	D.mconfigured = true;
	mdraw();
}
static void menu_close_ctx(void);
static void mls_closed(void *d, struct zwlr_layer_surface_v1 *s) { menu_close_ctx(); }
static const struct zwlr_layer_surface_v1_listener mls_listener = { .configure = mls_configure, .closed = mls_closed };

static void menu_close_ctx(void) {
	if (!D.msurf) return;
	if (b.ptr_surf == D.msurf) b.ptr_surf = NULL;
	if (D.psurf == D.msurf) D.psurf = NULL;
	zwlr_layer_surface_v1_destroy(D.mls);
	wl_surface_destroy(D.msurf);
	D.msurf = NULL;
	D.mls = NULL;
	shm_bufs_free(D.mbufs);
	D.mbufs[0].busy = D.mbufs[1].busy = false;
	mframe_pending = false;
	D.mconfigured = false;
}

static void add_mi(int id, const char *label, const char *icon) {
	if (D.nmi < 16) D.mi[D.nmi++] = (struct mitem){ id, label, icon };
}

static void menu_open_ctx(struct dout *o, double x, double y, bool on_item) {
	menu_close_ctx();
	D.nmi = 0;
	if (on_item) {
		int nsel = 0;
		for (int i = 0; i < D.n; i++) nsel += D.items[i].sel;
		add_mi(M_OPEN, "Open", "document-open;folder-open");
		if (nsel == 1) add_mi(M_RENAME, "Rename", "edit-rename;document-edit");
		if (nsel == 1) add_mi(M_COPYPATH, "Copy as path", "edit-copy");
		add_mi(0, NULL, NULL);
		add_mi(M_DELETE, "Delete", "edit-delete;user-trash");
	} else {
		add_mi(M_NEWFOLDER, "New folder", "folder-new");
		add_mi(M_NEWTEXT, "New text document", "document-new;text-x-generic");
		add_mi(M_NEWLINK, "New shortcut", "insert-link;emblem-symbolic-link");
		add_mi(0, NULL, NULL);
		add_mi(M_REFRESH, "Refresh", "view-refresh");
		add_mi(M_SORT, D.sort_by_date ? "Sort by name" : "Sort by date modified", "view-sort-ascending;view-sort");
		add_mi(0, NULL, NULL);
		add_mi(M_DISPLAY, "Display settings", "preferences-desktop-display;video-display");
		add_mi(M_PERSO, "Personalize", "preferences-desktop-wallpaper;preferences-desktop-theme");
		add_mi(0, NULL, NULL);
		add_mi(M_TERMINAL, "Open in Terminal", "utilities-terminal;terminal");
	}
	D.mw = MW;
	D.mh = mitem_y(D.nmi) + MPAD;
	int mx = (int)x, my = (int)y;
	if (mx + D.mw > o->w) mx = o->w - D.mw - 2;
	if (my + D.mh > o->h) my = my - D.mh > 0 ? my - D.mh : o->h - D.mh - 2;
	if (mx < 0) mx = 0;
	if (my < 0) my = 0;
	D.mhover = -1;
	D.mout = o;
	D.mx = mx; D.my = my;
	D.msurf = wl_compositor_create_surface(b.comp);
	D.mls = zwlr_layer_shell_v1_get_layer_surface(b.ls, D.msurf, o->out, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-desktop-menu");
	zwlr_layer_surface_v1_add_listener(D.mls, &mls_listener, NULL);
	zwlr_layer_surface_v1_set_size(D.mls, D.mw, D.mh);
	zwlr_layer_surface_v1_set_anchor(D.mls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
	zwlr_layer_surface_v1_set_margin(D.mls, my, 0, 0, mx);
	zwlr_layer_surface_v1_set_keyboard_interactivity(D.mls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	wl_surface_commit(D.msurf);
}

static void settings(const char *page) {
	char *argv[] = { "xde-settings", (char *)page, NULL };
	spawn(argv, NULL);
}

static void run_menu(int id) {
	int first = -1;
	for (int i = 0; i < D.n; i++) if (D.items[i].sel) { first = i; break; }
	menu_close_ctx();
	switch (id) {
	case M_OPEN: for (int i = 0; i < D.n; i++) if (D.items[i].sel) open_item(i); break;
	case M_RENAME: start_rename(first); break;
	case M_DELETE: delete_selected(); break;
	case M_COPYPATH: if (first >= 0) copy_path(first); break;
	case M_NEWFOLDER: create_new(true); break;
	case M_NEWTEXT: create_new(false); break;
	case M_NEWLINK: menu_pick(make_shortcut); break;
	case M_REFRESH: icons_clear(); icons_set_theme(b.conf); load_items(); idraw(); break;
	case M_SORT: D.sort_by_date = !D.sort_by_date; load_items(); idraw(); break;
	case M_DISPLAY: settings("display"); break;
	case M_PERSO: settings("personalization"); break;
	case M_TERMINAL: {
		const char *term = getenv("TERMINAL");
		if (!term) term = "foot";
		char *argv[] = { (char *)term, NULL };
		spawn(argv, D.dir);
		break;
	}
	}
}

/* ---------- outputs ---------- */

static void ls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial, uint32_t w, uint32_t h) {
	struct dout *o = d;
	zwlr_layer_surface_v1_ack_configure(s, serial);
	bool resized = o->w != (int)w || o->h != (int)h;
	o->w = w; o->h = h;
	o->configured = true;
	if (resized || !o->vp) {
		if (!o->vp) o->vp = wp_viewporter_get_viewport(b.vp, o->surf);
		wp_viewport_set_destination(o->vp, w, h);
	}
	wl_surface_attach(o->surf, D.clear, 0, 0);
	wl_surface_damage_buffer(o->surf, 0, 0, 1, 1);
	wl_surface_commit(o->surf);
	if (o == D.main) idraw();
}

static void dout_destroy(struct dout *o);
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *s) { dout_destroy(d); }
static const struct zwlr_layer_surface_v1_listener ls_listener = { .configure = ls_configure, .closed = ls_closed };

static struct wl_buffer *pixel_buffer(uint32_t argb) {
	int fd = memfd_create("xde-desktop", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, 4) < 0) { if (fd >= 0) close(fd); return NULL; }
	uint32_t *p = mmap(NULL, 4, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p != MAP_FAILED) { *p = argb; munmap(p, 4); }
	struct wl_shm_pool *pool = wl_shm_create_pool(b.shm, fd, 4);
	struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, 1, 1, 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return buf;
}

static void pick_main(void) {
	if (D.main && D.main->surf) return;
	if (D.isub) { wl_subsurface_destroy(D.isub); D.isub = NULL; }
	if (D.isurf) { wl_surface_destroy(D.isurf); D.isurf = NULL; }
	if (D.bvp) { wp_viewport_destroy(D.bvp); D.bvp = NULL; }
	if (D.bsub) { wl_subsurface_destroy(D.bsub); D.bsub = NULL; }
	if (D.bsurf) { wl_surface_destroy(D.bsurf); D.bsurf = NULL; }
	shm_bufs_free(D.ibufs);
	D.ibufs[0].busy = D.ibufs[1].busy = false;
	D.iframe_pending = false;
	D.main = NULL;
	for (int i = 0; i < D.nout; i++) if (D.outs[i].surf) { D.main = &D.outs[i]; break; }
	if (!D.main || !b.subcomp) return;
	D.isurf = wl_compositor_create_surface(b.comp);
	D.isub = wl_subcompositor_get_subsurface(b.subcomp, D.isurf, D.main->surf);
	wl_subsurface_set_position(D.isub, 0, 0);
	wl_subsurface_set_desync(D.isub);
	D.bsurf = wl_compositor_create_surface(b.comp);
	D.bsub = wl_subcompositor_get_subsurface(b.subcomp, D.bsurf, D.main->surf);
	wl_subsurface_set_desync(D.bsub);
	D.bvp = wp_viewporter_get_viewport(b.vp, D.bsurf);
	struct wl_region *empty = wl_compositor_create_region(b.comp);
	wl_surface_set_input_region(D.bsurf, empty);
	wl_region_destroy(empty);
	if (D.main->configured) { wl_surface_commit(D.main->surf); idraw(); }
}

static void dout_create(struct dout *o) {
	o->surf = wl_compositor_create_surface(b.comp);
	o->ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, o->surf, o->out, ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM, "xde-desktop");
	zwlr_layer_surface_v1_add_listener(o->ls, &ls_listener, o);
	zwlr_layer_surface_v1_set_anchor(o->ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_size(o->ls, 0, 0);
	zwlr_layer_surface_v1_set_exclusive_zone(o->ls, 0);
	zwlr_layer_surface_v1_set_keyboard_interactivity(o->ls, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	wl_surface_commit(o->surf);
}

static void dout_destroy(struct dout *o) {
	if (!o->surf) return;
	if (D.mout == o) menu_close_ctx();
	bool was_main = o == D.main;
	if (was_main) {
		if (D.isub) { wl_subsurface_destroy(D.isub); D.isub = NULL; }
		if (D.isurf) { wl_surface_destroy(D.isurf); D.isurf = NULL; }
		if (D.bvp) { wp_viewport_destroy(D.bvp); D.bvp = NULL; }
		if (D.bsub) { wl_subsurface_destroy(D.bsub); D.bsub = NULL; }
		if (D.bsurf) { wl_surface_destroy(D.bsurf); D.bsurf = NULL; }
		shm_bufs_free(D.ibufs);
		D.ibufs[0].busy = D.ibufs[1].busy = false;
		D.iframe_pending = false;
	}
	if (D.psurf == o->surf) D.psurf = NULL;
	if (b.ptr_surf == o->surf) b.ptr_surf = NULL;
	if (o->vp) wp_viewport_destroy(o->vp);
	zwlr_layer_surface_v1_destroy(o->ls);
	wl_surface_destroy(o->surf);
	if (o->out) wl_output_release(o->out);
	memset(o, 0, sizeof(*o));
	if (was_main) { D.main = NULL; pick_main(); }
}

void desktop_output_add(uint32_t name, struct wl_output *out) {
	if (!b.vp || !b.ls) { wl_output_release(out); return; }
	struct dout *o = NULL;
	for (int i = 0; i < D.nout && !o; i++) if (!D.outs[i].surf) o = &D.outs[i];
	if (!o && D.nout < DOUT_MAX) o = &D.outs[D.nout++];
	if (!o) { wl_output_release(out); return; }
	o->name = name;
	o->out = out;
	dout_create(o);
	pick_main();
}

void desktop_output_remove(uint32_t name) {
	for (int i = 0; i < D.nout; i++) if (D.outs[i].surf && D.outs[i].name == name) { dout_destroy(&D.outs[i]); return; }
}

bool desktop_owns(struct wl_surface *s) {
	if (!s) return false;
	if (s == D.msurf) return true;
	for (int i = 0; i < D.nout; i++) if (D.outs[i].surf == s) return true;
	return false;
}

static struct dout *dout_of(struct wl_surface *s) {
	for (int i = 0; i < D.nout; i++) if (s && D.outs[i].surf == s) return &D.outs[i];
	return NULL;
}

/* ---------- pointer ---------- */

void desktop_enter(struct wl_surface *s, double x, double y) {
	D.psurf = s;
	desktop_motion(x, y);
}

void desktop_leave(struct wl_surface *s) {
	if (s == D.msurf) { if (D.mhover != -1) { D.mhover = -1; mdraw(); } }
	else if (D.hover != -1) { D.hover = -1; idraw(); }
	D.psurf = NULL;
}

void desktop_motion(double x, double y) {
	if (D.psurf && D.psurf == D.msurf) {
		int h = mitem_at(x, y);
		if (h != D.mhover) { D.mhover = h; mdraw(); }
		return;
	}
	D.px = x; D.py = y;
	struct dout *o = dout_of(D.psurf);
	if (o != D.main) return;
	if (D.down && !D.banding && D.press_item < 0 && (abs((int)(x - D.down_x)) > 4 || abs((int)(y - D.down_y)) > 4))
		D.banding = true;
	if (D.banding) { band_update(); return; }
	int h = item_at(x, y);
	if (h != D.hover) { D.hover = h; idraw(); }
}

void desktop_button(uint32_t button, bool pressed, uint32_t time, bool ctrl, bool shift) {
	if (D.psurf && D.psurf == D.msurf) {
		if (!pressed && button == BTN_LEFT && D.mhover >= 0) run_menu(D.mi[D.mhover].id);
		return;
	}
	struct dout *o = dout_of(D.psurf);
	if (!o) return;
	if (D.msurf && pressed) menu_close_ctx();
	int it = o == D.main ? item_at(D.px, D.py) : -1;
	if (D.ren >= 0 && pressed && it != D.ren) finish_rename(true);
	if (button == BTN_RIGHT) {
		if (!pressed) return;
		if (it >= 0 && !D.items[it].sel) select_only(it);
		if (it < 0) for (int i = 0; i < D.n; i++) D.items[i].sel = false;
		idraw();
		menu_open_ctx(o, D.px, D.py, it >= 0);
		return;
	}
	if (button != BTN_LEFT) return;
	if (pressed) {
		D.down = true;
		D.down_x = D.px; D.down_y = D.py;
		D.press_item = it;
		if (it >= 0) {
			bool dbl = it == D.last_click_item && time - D.last_click_t < 500;
			D.last_click_item = it;
			D.last_click_t = time;
			if (ctrl) { D.items[it].sel = !D.items[it].sel; D.anchor = it; }
			else if (shift && D.anchor >= 0) {
				int a = D.anchor < it ? D.anchor : it, z = D.anchor < it ? it : D.anchor;
				for (int i = 0; i < D.n; i++) D.items[i].sel = i >= a && i <= z;
			} else if (!D.items[it].sel) select_only(it);
			idraw();
			if (dbl) { D.last_click_item = -1; open_item(it); }
		} else {
			D.last_click_item = -1;
			if (!ctrl) { for (int i = 0; i < D.n; i++) D.items[i].sel = false; idraw(); }
		}
	} else {
		/* plain click on a selected item in a group selects just that one */
		if (D.press_item >= 0 && !D.banding && !ctrl && !shift) {
			bool others = false;
			for (int i = 0; i < D.n; i++) if (i != D.press_item && D.items[i].sel) others = true;
			if (others && item_at(D.px, D.py) == D.press_item) { select_only(D.press_item); idraw(); }
		}
		D.down = false;
		if (D.banding) { D.banding = false; band_update(); }
		D.press_item = -1;
	}
}

/* ---------- keyboard ---------- */

bool desktop_kb_owns(struct wl_surface *s) { return desktop_owns(s); }

void desktop_kb_enter(struct wl_surface *s) { D.kb = desktop_owns(s); }

void desktop_kb_leave(struct wl_surface *s) {
	if (s && s == D.msurf) menu_close_ctx();
	else if (dout_of(s)) { D.kb = false; if (D.ren >= 0) finish_rename(true); }
}

static void ren_type(const char *utf8) {
	if (D.ren_fresh) {
		/* replace the base name, keep the extension (files) */
		const char *dot = D.items[D.ren].dir ? NULL : strrchr(D.ren_text, '.');
		char ext[128] = "";
		if (dot && dot != D.ren_text) snprintf(ext, sizeof(ext), "%s", dot);
		snprintf(D.ren_text, sizeof(D.ren_text), "%s%s", utf8, ext);
		D.ren_fresh = false;
		D.ren_caret = strlen(utf8);
		return;
	}
	/* insert at the caret (it sits before the extension after a fresh edit) */
	size_t l = strlen(D.ren_text), n = strlen(utf8);
	if (l + n >= sizeof(D.ren_text)) return;
	if (D.ren_caret > l) D.ren_caret = l;
	memmove(D.ren_text + D.ren_caret + n, D.ren_text + D.ren_caret, l - D.ren_caret + 1);
	memcpy(D.ren_text + D.ren_caret, utf8, n);
	D.ren_caret += n;
}

void desktop_key(uint32_t sym, const char *utf8, bool ctrl) {
	if (D.msurf) {
		int dir = 0;
		if (sym == XKB_KEY_Escape) { menu_close_ctx(); return; }
		if (sym == XKB_KEY_Down) dir = 1;
		else if (sym == XKB_KEY_Up) dir = -1;
		else if ((sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) && D.mhover >= 0) { run_menu(D.mi[D.mhover].id); return; }
		if (dir) {
			int k = D.mhover;
			for (int t = 0; t < D.nmi; t++) {
				k = (k + dir + D.nmi) % D.nmi;
				if (D.mi[k].id) break;
			}
			D.mhover = k;
			mdraw();
		}
		return;
	}
	if (D.ren >= 0) {
		switch (sym) {
		case XKB_KEY_Return: case XKB_KEY_KP_Enter: finish_rename(true); return;
		case XKB_KEY_Escape: finish_rename(false); return;
		case XKB_KEY_BackSpace:
			if (D.ren_fresh) {
				const char *dot = D.items[D.ren].dir ? NULL : strrchr(D.ren_text, '.');
				char ext[128] = "";
				if (dot && dot != D.ren_text) snprintf(ext, sizeof(ext), "%s", dot);
				snprintf(D.ren_text, sizeof(D.ren_text), "%s", ext);
				D.ren_fresh = false;
				D.ren_caret = 0;
			} else if (D.ren_caret > 0) {
				size_t n = D.ren_caret;
				do n--; while (n > 0 && ((unsigned char)D.ren_text[n] & 0xc0) == 0x80);
				memmove(D.ren_text + n, D.ren_text + D.ren_caret, strlen(D.ren_text + D.ren_caret) + 1);
				D.ren_caret = n;
			}
			idraw();
			return;
		case XKB_KEY_Left:
			if (D.ren_fresh) { D.ren_fresh = false; D.ren_caret = 0; }
			else if (D.ren_caret > 0) { do D.ren_caret--; while (D.ren_caret > 0 && ((unsigned char)D.ren_text[D.ren_caret] & 0xc0) == 0x80); }
			idraw();
			return;
		case XKB_KEY_Right:
			if (D.ren_fresh) { D.ren_fresh = false; D.ren_caret = strlen(D.ren_text); }
			else if (D.ren_text[D.ren_caret]) { do D.ren_caret++; while (((unsigned char)D.ren_text[D.ren_caret] & 0xc0) == 0x80); }
			idraw();
			return;
		case XKB_KEY_Home: D.ren_fresh = false; D.ren_caret = 0; idraw(); return;
		case XKB_KEY_End: D.ren_fresh = false; D.ren_caret = strlen(D.ren_text); idraw(); return;
		}
		if (utf8 && (unsigned char)utf8[0] >= 0x20 && utf8[0] != 0x7f && utf8[0] != '/') { ren_type(utf8); idraw(); }
		return;
	}
	int first = -1, nsel = 0;
	for (int i = 0; i < D.n; i++) if (D.items[i].sel) { if (first < 0) first = i; nsel++; }
	switch (sym) {
	case XKB_KEY_F2: if (nsel == 1) start_rename(first); return;
	case XKB_KEY_Delete: if (nsel) delete_selected(); return;
	case XKB_KEY_F5: load_items(); idraw(); return;
	case XKB_KEY_Return: case XKB_KEY_KP_Enter:
		for (int i = 0; i < D.n; i++) if (D.items[i].sel) open_item(i);
		return;
	case XKB_KEY_Escape: for (int i = 0; i < D.n; i++) D.items[i].sel = false; idraw(); return;
	case XKB_KEY_Up: case XKB_KEY_Down: case XKB_KEY_Left: case XKB_KEY_Right: {
		if (!D.n) return;
		int i = first < 0 ? 0 : first, r = rows();
		if (first >= 0) {
			if (sym == XKB_KEY_Up && i % r > 0) i--;
			else if (sym == XKB_KEY_Down && i % r < r - 1 && i + 1 < D.n) i++;
			else if (sym == XKB_KEY_Left && i - r >= 0) i -= r;
			else if (sym == XKB_KEY_Right && i + r < D.n) i += r;
		}
		select_only(i);
		idraw();
		return;
	}
	}
	if (ctrl && (sym == XKB_KEY_a || sym == XKB_KEY_A)) {
		for (int i = 0; i < D.n; i++) D.items[i].sel = true;
		idraw();
		return;
	}
	/* type to select: first item starting with the letter */
	if (!ctrl && utf8 && isalnum((unsigned char)utf8[0])) {
		int start = first >= 0 ? first + 1 : 0;
		for (int k = 0; k < D.n; k++) {
			int i = (start + k) % D.n;
			if (tolower((unsigned char)D.items[i].label[0]) == tolower((unsigned char)utf8[0])) { select_only(i); idraw(); return; }
		}
	}
}

/* ---------- init / watch ---------- */

int desktop_fd(void) { return D.ifd; }

void desktop_dispatch(void) {
	char ev[4096];
	bool hit = false;
	ssize_t n;
	while ((n = read(D.ifd, ev, sizeof(ev))) > 0) hit = true;
	if (!hit) return;
	load_items();
	idraw();
}

void desktop_init(void) {
	D.font = paint_font(b.datadir, "pixelsize=12");
	desktop_dir(D.dir, sizeof(D.dir));
	mkdir(D.dir, 0755);
	D.ifd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	if (D.ifd >= 0) D.wd = inotify_add_watch(D.ifd, D.dir, IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_CLOSE_WRITE | IN_ATTRIB);
	D.clear = pixel_buffer(0);
	D.band_px = pixel_buffer(0x40306a9c);
	load_items();
}

void desktop_dump(FILE *f) {
	fprintf(f, "desk\t%s\t%d\t%d\t%d\t%d\n", D.dir, D.n, D.main ? D.main->w : 0, D.main ? D.main->h : 0, D.msurf != NULL);
	for (int i = 0; i < D.n; i++) {
		int x, y;
		cell_pos(i, &x, &y);
		fprintf(f, "ditem\t%d\t%s\t%s\t%d\t%d\t%d\t%d\n", i, D.items[i].file, D.items[i].label,
			x + CW / 2, y + CH / 2, D.items[i].sel, i == D.ren);
	}
	for (int i = 0; D.msurf && i < D.nmi; i++)
		if (D.mi[i].id) fprintf(f, "dmenu\t%d\t%s\t%d\t%d\n", i, D.mi[i].label, D.mx + D.mw / 2, D.my + mitem_y(i) + MROW / 2);
}
