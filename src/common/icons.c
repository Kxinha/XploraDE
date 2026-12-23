/* Icon theme lookup, see icons.h. Only touches the disk on a cache miss. */
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <png.h>
#include <nanosvg/nanosvg.h>
#include <nanosvg/nanosvgrast.h>
#include "icons.h"
#include "themefile.h"

#define MAXTHEMES 8
#define MAXBASES 12
#define CACHE_MAX 160

struct idir { char *path; int size, min, max, thr; char type; /* F fixed, S scalable, T threshold */ };
struct theme { char name[64]; struct idir *dirs; int ndirs; };

static char bases[MAXBASES][PATH_MAX];
static int nbases;
static struct theme themes[MAXTHEMES];
static int nthemes;
static bool ready;
static char want_theme[64];

struct entry { char *name; int size; uint32_t *px; unsigned long used; };
static struct entry cache[CACHE_MAX];
static int ncache;
static unsigned long tick;

static void add_base(const char *p) {
	if (nbases >= MAXBASES || !p || !*p) return;
	for (int i = 0; i < nbases; i++) if (!strcmp(bases[i], p)) return;
	snprintf(bases[nbases++], PATH_MAX, "%s", p);
}

static bool theme_index(const char *name, char *out, size_t n) {
	for (int i = 0; i < nbases; i++) {
		snprintf(out, n, "%s/%s/index.theme", bases[i], name);
		if (!access(out, R_OK)) return true;
	}
	return false;
}

static bool have_theme(const char *name) {
	for (int i = 0; i < nthemes; i++) if (!strcmp(themes[i].name, name)) return true;
	return false;
}

/* Parses one index.theme; queues its Inherits= themes. */
static void load_theme(const char *name, char inherits[][64], int *ninh) {
	char path[PATH_MAX];
	if (nthemes >= MAXTHEMES || have_theme(name) || !theme_index(name, path, sizeof(path))) return;
	FILE *f = fopen(path, "r");
	if (!f) return;
	struct theme *t = &themes[nthemes++];
	memset(t, 0, sizeof(*t));
	snprintf(t->name, sizeof(t->name), "%s", name);
	/* hicolor's Directories= line is over 11 KB: read whole lines */
	char *line = NULL, sect[256] = "";
	size_t cap = 0;
	struct idir *cur = NULL;
	while (getline(&line, &cap, f) > 0) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') {
			char *e = strchr(line, ']');
			if (e) *e = 0;
			snprintf(sect, sizeof(sect), "%s", line + 1);
			cur = NULL;
			for (int i = 0; i < t->ndirs; i++) if (!strcmp(t->dirs[i].path, sect)) cur = &t->dirs[i];
			continue;
		}
		char *eq = strchr(line, '=');
		if (!eq) continue;
		*eq = 0;
		char *k = line, *v = eq + 1;
		if (!strcmp(sect, "Icon Theme")) {
			if (!strcmp(k, "Directories")) {
				for (char *s = strtok(v, ","); s; s = strtok(NULL, ",")) {
					while (*s == ' ') s++;
					if (!*s) continue;
					struct idir *d = realloc(t->dirs, (t->ndirs + 1) * sizeof(*d));
					if (!d) break;
					t->dirs = d;
					d[t->ndirs++] = (struct idir){ strdup(s), 0, 0, 0, 2, 'T' };
				}
			} else if (!strcmp(k, "Inherits")) {
				for (char *s = strtok(v, ","); s && *ninh < MAXTHEMES; s = strtok(NULL, ","))
					snprintf(inherits[(*ninh)++], 64, "%s", s);
			}
		} else if (cur) {
			if (!strcmp(k, "Size")) cur->size = atoi(v);
			else if (!strcmp(k, "MinSize")) cur->min = atoi(v);
			else if (!strcmp(k, "MaxSize")) cur->max = atoi(v);
			else if (!strcmp(k, "Threshold")) cur->thr = atoi(v);
			else if (!strcmp(k, "Type")) cur->type = v[0];
			else if (!strcmp(k, "Scale") && atoi(v) > 1) cur->size = -1; /* HiDPI copies: skip */
		}
	}
	free(line);
	fclose(f);
	for (int i = 0; i < t->ndirs; i++) {
		struct idir *d = &t->dirs[i];
		if (!d->min) d->min = d->size;
		if (!d->max) d->max = d->size;
	}
}

static void kde_theme(char *out, size_t n) {
	const char *home = getenv("HOME");
	const char *xc = getenv("XDG_CONFIG_HOME");
	char p[PATH_MAX], line[512];
	if (xc && *xc) snprintf(p, sizeof(p), "%s/kdeglobals", xc);
	else if (home) snprintf(p, sizeof(p), "%s/.config/kdeglobals", home);
	else return;
	FILE *f = fopen(p, "r");
	if (!f) return;
	bool in = false;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') { in = !strcmp(line, "[Icons]"); continue; }
		if (in && !strncmp(line, "Theme=", 6)) { snprintf(out, n, "%s", line + 6); break; }
	}
	fclose(f);
}

static void setup(void) {
	if (ready) return;
	ready = true;
	const char *home = getenv("HOME"), *dh = getenv("XDG_DATA_HOME"), *dd = getenv("XDG_DATA_DIRS");
	char p[PATH_MAX];
	if (dh && *dh) { snprintf(p, sizeof(p), "%s/icons", dh); add_base(p); }
	else if (home) { snprintf(p, sizeof(p), "%s/.local/share/icons", home); add_base(p); }
	if (home) { snprintf(p, sizeof(p), "%s/.icons", home); add_base(p); }
	char dirs[2048];
	snprintf(dirs, sizeof(dirs), "%s", dd && *dd ? dd : "/usr/local/share:/usr/share");
	for (char *s = strtok(dirs, ":"); s; s = strtok(NULL, ":")) { snprintf(p, sizeof(p), "%s/icons", s); add_base(p); }
	add_base("/usr/share/icons");

	char first[64] = "";
	snprintf(first, sizeof(first), "%s", want_theme);
	if (!*first || !theme_index(first, p, sizeof(p))) {
		first[0] = 0;
		kde_theme(first, sizeof(first));
	}
	const char *pref[] = { first, "Papirus-Dark", "Papirus", "breeze", "Adwaita" };
	char start[64] = "hicolor";
	for (int i = 0; i < 5; i++)
		if (*pref[i] && theme_index(pref[i], p, sizeof(p))) { snprintf(start, sizeof(start), "%s", pref[i]); break; }
	/* breadth first through Inherits=, hicolor last */
	char queue[MAXTHEMES * 2][64];
	int nq = 0, qi = 0;
	snprintf(queue[nq++], 64, "%s", start);
	while (qi < nq && nthemes < MAXTHEMES - 1) {
		char inh[MAXTHEMES][64];
		int ninh = 0;
		if (strcmp(queue[qi], "hicolor")) load_theme(queue[qi], inh, &ninh);
		qi++;
		for (int i = 0; i < ninh && nq < MAXTHEMES * 2; i++) snprintf(queue[nq++], 64, "%s", inh[i]);
	}
	char none[MAXTHEMES][64];
	int nn = 0;
	load_theme("hicolor", none, &nn);
}

static int distance(struct idir *d, int size) {
	if (d->size < 0) return INT_MAX;
	switch (d->type) {
	case 'F': return abs(d->size - size);
	case 'S':
		if (size < d->min) return d->min - size;
		if (size > d->max) return size - d->max;
		return 0;
	default:
		if (size < d->size - d->thr) return d->size - d->thr - size;
		if (size > d->size + d->thr) return size - d->size - d->thr;
		return 0;
	}
}

static int g_size;
static struct idir *g_dirs;
static int dir_cmp(const void *a, const void *b) {
	int ia = *(const int *)a, ib = *(const int *)b;
	int da = distance(&g_dirs[ia], g_size), db = distance(&g_dirs[ib], g_size);
	if (da != db) return da - db;
	/* same distance: prefer the bigger bitmap (downscaling looks better) */
	return g_dirs[ib].size - g_dirs[ia].size;
}

static bool try_file(char *out, size_t n, const char *dir, const char *name) {
	static const char *ext[] = { ".png", ".svg" };
	for (int e = 0; e < 2; e++) {
		snprintf(out, n, "%s/%s%s", dir, name, ext[e]);
		if (!access(out, R_OK)) return true;
	}
	return false;
}

static bool find_file(const char *name, int size, char *out, size_t n) {
	if (name[0] == '/') { snprintf(out, n, "%s", name); return !access(out, R_OK); }
	char dir[PATH_MAX];
	for (int t = 0; t < nthemes; t++) {
		struct theme *th = &themes[t];
		if (!th->ndirs) continue;
		int *order = malloc(th->ndirs * sizeof(int));
		if (!order) return false;
		for (int i = 0; i < th->ndirs; i++) order[i] = i;
		g_size = size; g_dirs = th->dirs;
		qsort(order, th->ndirs, sizeof(int), dir_cmp);
		for (int i = 0; i < th->ndirs; i++) {
			struct idir *d = &th->dirs[order[i]];
			if (d->size < 0) continue;
			for (int b = 0; b < nbases; b++) {
				snprintf(dir, sizeof(dir), "%s/%s/%s", bases[b], th->name, d->path);
				if (try_file(out, n, dir, name)) { free(order); return true; }
			}
		}
		free(order);
	}
	return try_file(out, n, "/usr/share/pixmaps", name);
}

/* RGBA straight -> premultiplied little endian ARGB */
static void premultiply_rgba(uint32_t *px, int count) {
	unsigned char *p = (unsigned char *)px;
	for (int i = 0; i < count; i++, p += 4) {
		unsigned r = p[0], g = p[1], b = p[2], a = p[3];
		px[i] = (uint32_t)a << 24 | ((r * a + 127) / 255) << 16 | ((g * a + 127) / 255) << 8 | ((b * a + 127) / 255);
	}
}

static uint32_t *raster_svg(const char *path, int size) {
	NSVGimage *img = nsvgParseFromFile(path, "px", 96.0f);
	if (!img) return NULL;
	if (img->width <= 0 || img->height <= 0) { nsvgDelete(img); return NULL; }
	uint32_t *px = calloc((size_t)size * size, 4);
	NSVGrasterizer *r = nsvgCreateRasterizer();
	if (px && r) {
		float k = size / fmaxf(img->width, img->height);
		float ox = (size - img->width * k) / 2, oy = (size - img->height * k) / 2;
		nsvgRasterize(r, img, ox, oy, k, (unsigned char *)px, size, size, size * 4);
		premultiply_rgba(px, size * size);
	}
	if (r) nsvgDeleteRasterizer(r);
	nsvgDelete(img);
	return px;
}

static uint32_t *raster_png(const char *path, int size) {
	png_image img = { .version = PNG_IMAGE_VERSION };
	if (!png_image_begin_read_from_file(&img, path)) return NULL;
	img.format = PNG_FORMAT_RGBA;
	if (img.width > 1024 || img.height > 1024) { png_image_free(&img); return NULL; }
	int w = img.width, h = img.height;
	uint32_t *src = malloc((size_t)w * h * 4);
	if (!src || !png_image_finish_read(&img, NULL, src, 0, NULL)) { free(src); png_image_free(&img); return NULL; }
	premultiply_rgba(src, w * h);
	uint32_t *dst = calloc((size_t)size * size, 4);
	if (dst) {
		pixman_image_t *si = pixman_image_create_bits(PIXMAN_a8r8g8b8, w, h, src, w * 4);
		pixman_image_t *di = pixman_image_create_bits(PIXMAN_a8r8g8b8, size, size, dst, size * 4);
		double k = (double)size / (w > h ? w : h);
		pixman_transform_t t;
		pixman_transform_init_scale(&t, pixman_double_to_fixed(1 / k), pixman_double_to_fixed(1 / k));
		pixman_image_set_transform(si, &t);
		/* big bitmaps shrunk a lot need a real box filter, bilinear alone aliases */
		if (k < 0.75) {
			int np = 0;
			pixman_fixed_t *params = pixman_filter_create_separable_convolution(&np,
				pixman_double_to_fixed(1 / k), pixman_double_to_fixed(1 / k),
				PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_LINEAR, PIXMAN_KERNEL_LINEAR, 2, 2);
			if (params) { pixman_image_set_filter(si, PIXMAN_FILTER_SEPARABLE_CONVOLUTION, params, np); free(params); }
		} else pixman_image_set_filter(si, PIXMAN_FILTER_BILINEAR, NULL, 0);
		int ox = (int)((size - w * k) / 2), oy = (int)((size - h * k) / 2);
		pixman_image_composite32(PIXMAN_OP_SRC, si, NULL, di, 0, 0, 0, 0, ox, oy, size, size);
		pixman_image_unref(si);
		pixman_image_unref(di);
	}
	free(src);
	return dst;
}

bool icons_set_theme(const char *conf_path) {
	char t[64] = "";
	if (conf_path) themefile_conf_get(conf_path, "icon_theme", t, sizeof(t), "");
	if (ready && !strcmp(t, want_theme)) return false;
	snprintf(want_theme, sizeof(want_theme), "%s", t);
	icons_clear();
	return true;
}

void icons_clear(void) {
	for (int i = 0; i < ncache; i++) { free(cache[i].name); free(cache[i].px); }
	ncache = 0;
	for (int i = 0; i < nthemes; i++) {
		for (int j = 0; j < themes[i].ndirs; j++) free(themes[i].dirs[j].path);
		free(themes[i].dirs);
	}
	nthemes = 0;
	nbases = 0;
	ready = false;
}

static uint32_t *load_icon(const char *name, int size) {
	char path[PATH_MAX], nm[256];
	snprintf(nm, sizeof(nm), "%s", name);
	/* "name.png" in Icon= is allowed by old apps: strip it unless it is a path */
	if (nm[0] != '/') {
		char *dot = strrchr(nm, '.');
		if (dot && (!strcasecmp(dot, ".png") || !strcasecmp(dot, ".svg") || !strcasecmp(dot, ".xpm"))) *dot = 0;
	}
	if (!find_file(nm, size, path, sizeof(path))) return NULL;
	size_t l = strlen(path);
	if (l > 4 && !strcasecmp(path + l - 4, ".svg")) return raster_svg(path, size);
	if (l > 4 && !strcasecmp(path + l - 4, ".png")) return raster_png(path, size);
	return NULL;
}

const uint32_t *icon_get(const char *name, int size) {
	if (!name || !*name || size <= 0 || size > 512) return NULL;
	setup();
	tick++;
	for (int i = 0; i < ncache; i++)
		if (cache[i].size == size && !strcmp(cache[i].name, name)) { cache[i].used = tick; return cache[i].px; }
	uint32_t *px = load_icon(name, size);
	int slot = ncache;
	if (ncache == CACHE_MAX) {
		slot = 0;
		for (int i = 1; i < ncache; i++) if (cache[i].used < cache[slot].used) slot = i;
		free(cache[slot].name);
		free(cache[slot].px);
	} else ncache++;
	cache[slot] = (struct entry){ strdup(name), size, px, tick };
	return px;
}

void icon_forget(const char *name, int size) {
	for (int i = 0; i < ncache; i++) {
		if (cache[i].size != size || strcmp(cache[i].name, name)) continue;
		free(cache[i].name);
		free(cache[i].px);
		cache[i] = cache[--ncache];
		return;
	}
}

bool icon_draw(struct canvas *c, int x, int y, int size, const char *name) {
	int W = paint_pw(c), H = paint_ph(c);
	x = paint_at(c, x); y = paint_at(c, y); size = paint_at(c, size);
	const uint32_t *px = icon_get(name, size);
	if (!px) return false;
	for (int j = 0; j < size; j++) {
		int yy = y + j;
		if (yy < 0 || yy >= H) continue;
		for (int i = 0; i < size; i++) {
			int xx = x + i;
			uint32_t s = px[j * size + i];
			if (xx < 0 || xx >= W || !(s >> 24)) continue;
			uint32_t *d = &c->px[(size_t)yy * W + xx];
			*d = (s >> 24) == 255 ? s : over(s, *d);
		}
	}
	return true;
}

bool icon_draw_any(struct canvas *c, int x, int y, int size, const char *names) {
	char buf[512];
	snprintf(buf, sizeof(buf), "%s", names);
	char *save = NULL;
	for (char *s = strtok_r(buf, ";", &save); s; s = strtok_r(NULL, ";", &save))
		if (icon_draw(c, x, y, size, s)) return true;
	return false;
}

/* ---------- app id -> Icon= ---------- */
struct appicon { char *id, *icon; };
static struct appicon *amap;
static int namap;

static char *desktop_icon(const char *path, const char *wmclass, bool *wm_match) {
	FILE *f = fopen(path, "r");
	if (!f) return NULL;
	char line[1024], *icon = NULL;
	bool main = false;
	if (wm_match) *wm_match = false;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') { main = !strcmp(line, "[Desktop Entry]"); continue; }
		if (!main) continue;
		if (!strncmp(line, "Icon=", 5) && !icon) icon = strdup(line + 5);
		else if (wmclass && wm_match && !strncmp(line, "StartupWMClass=", 15) && !strcasecmp(line + 15, wmclass))
			*wm_match = true;
	}
	fclose(f);
	return icon;
}

static void app_dirs(char out[][PATH_MAX], int *n) {
	const char *home = getenv("HOME"), *dh = getenv("XDG_DATA_HOME"), *dd = getenv("XDG_DATA_DIRS");
	*n = 0;
	if (dh && *dh) snprintf(out[(*n)++], PATH_MAX, "%s/applications", dh);
	else if (home) snprintf(out[(*n)++], PATH_MAX, "%s/.local/share/applications", home);
	if (home) snprintf(out[(*n)++], PATH_MAX, "%s/.local/share/flatpak/exports/share/applications", home);
	snprintf(out[(*n)++], PATH_MAX, "/var/lib/flatpak/exports/share/applications");
	char dirs[2048];
	snprintf(dirs, sizeof(dirs), "%s", dd && *dd ? dd : "/usr/local/share:/usr/share");
	for (char *s = strtok(dirs, ":"); s && *n < 8; s = strtok(NULL, ":")) snprintf(out[(*n)++], PATH_MAX, "%s/applications", s);
}

const char *icon_for_app(const char *app_id) {
	if (!app_id || !*app_id) return NULL;
	for (int i = 0; i < namap; i++) if (!strcmp(amap[i].id, app_id)) return amap[i].icon;
	char dirs[8][PATH_MAX], path[PATH_MAX * 2];
	int nd;
	app_dirs(dirs, &nd);
	char *icon = NULL;
	char lower[256];
	snprintf(lower, sizeof(lower), "%s", app_id);
	for (char *p = lower; *p; p++) *p = tolower((unsigned char)*p);
	const char *tries[] = { app_id, lower };
	for (int t = 0; t < 2 && !icon; t++)
		for (int d = 0; d < nd && !icon; d++) {
			snprintf(path, sizeof(path), "%s/%s%s", dirs[d], tries[t],
				strstr(tries[t], ".desktop") ? "" : ".desktop");
			icon = desktop_icon(path, NULL, NULL);
		}
	/* X11/Electron apps: match StartupWMClass, or a desktop file ending in .<id>.desktop */
	for (int d = 0; d < nd && !icon; d++) {
		DIR *dir = opendir(dirs[d]);
		if (!dir) continue;
		struct dirent *e;
		while (!icon && (e = readdir(dir))) {
			size_t l = strlen(e->d_name);
			if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
			snprintf(path, sizeof(path), "%s/%s", dirs[d], e->d_name);
			char tail[300];
			snprintf(tail, sizeof(tail), ".%s.desktop", lower);
			bool wm = false;
			char *ic = desktop_icon(path, app_id, &wm);
			bool name_match = l > strlen(tail) && !strcasecmp(e->d_name + l - strlen(tail), tail);
			if (wm || name_match) icon = ic;
			else free(ic);
		}
		closedir(dir);
	}
	/* Steam games: steam_app_N, Steam made a desktop file running rungameid/N
	 * and installed hicolor steam_icon_N */
	unsigned long gid = 0;
	if (!icon && sscanf(lower, "steam_app_%lu", &gid) == 1 && gid) {
		char want[64];
		snprintf(want, sizeof(want), "steam_icon_%lu", gid);
		if (icon_get(want, 32)) icon = strdup(want);
		else icon = strdup("steam");
	}
	/* last try: a desktop file whose Exec program or Name is the id (anydesk, golivebypass) */
	for (int d = 0; d < nd && !icon; d++) {
		DIR *dir = opendir(dirs[d]);
		if (!dir) continue;
		struct dirent *e;
		while (!icon && (e = readdir(dir))) {
			size_t l = strlen(e->d_name);
			if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
			snprintf(path, sizeof(path), "%s/%s", dirs[d], e->d_name);
			FILE *f = fopen(path, "r");
			if (!f) continue;
			char line[1024], ic[512] = "", prog[256] = "", name[256] = "";
			bool main = false;
			while (fgets(line, sizeof(line), f)) {
				line[strcspn(line, "\r\n")] = 0;
				if (line[0] == '[') { main = !strcmp(line, "[Desktop Entry]"); continue; }
				if (!main) continue;
				if (!strncmp(line, "Icon=", 5) && !ic[0]) snprintf(ic, sizeof(ic), "%s", line + 5);
				else if (!strncmp(line, "Name=", 5) && !name[0]) snprintf(name, sizeof(name), "%s", line + 5);
				else if (!strncmp(line, "Exec=", 5) && !prog[0]) {
					char *s = line + 5;
					while (*s == ' ') s++;
					if (*s == '"') s++;
					char *end = s + strcspn(s, " \"");
					*end = 0;
					char *b = strrchr(s, '/');
					snprintf(prog, sizeof(prog), "%s", b ? b + 1 : s);
				}
			}
			fclose(f);
			if (ic[0] && ((prog[0] && !strcasecmp(prog, app_id)) || (name[0] && !strcasecmp(name, app_id))))
				icon = strdup(ic);
		}
		closedir(dir);
	}
	if (!icon) icon = strdup(lower);
	struct appicon *m = realloc(amap, (namap + 1) * sizeof(*m));
	if (!m) { free(icon); return NULL; }
	amap = m;
	amap[namap++] = (struct appicon){ strdup(app_id), icon };
	return icon;
}
