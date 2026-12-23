/* System tray: StatusNotifierWatcher + host (org.kde.* names, which is what
 * KStatusNotifierItem, Qt QSystemTrayIcon, libappindicator, Electron and
 * Chromium actually use) and a com.canonical.dbusmenu client drawn as a Win11
 * context menu. Runs on the bar's sd-bus connection, no thread, no toolkit.
 * Icons: IconPixmap (ARGB32 network order) or IconName looked up as PNG in
 * IconThemePath, hicolor and /usr/share/pixmaps; scaled once to 16 px. */
#define _GNU_SOURCE
#include <errno.h>
#include <arpa/inet.h>
#include <glob.h>
#include <png.h>
#include <stdio.h>
#include <systemd/sd-bus.h>
#include "shell.h"
#include "tray.h"

#define MAXI 24
#define IC 16
#define SNI "org.kde.StatusNotifierItem"
#define WATCHER "org.kde.StatusNotifierWatcher"
#define DBM "com.canonical.dbusmenu"
#define MROW 32
#define MSEP 9
#define MPAD 4

struct item {
	char *svc, *path;
	char *owner;            /* unique bus name that registered it: it going away removes the item */
	char *id, *title, *status, *icon_name, *theme_path, *menu;
	bool is_menu, has_icon;
	int policy, rank;
	char key[32];
	uint32_t icon[IC * IC]; /* premultiplied, ready to blit */
	sd_bus_slot *get, *sig;
};

struct mnode {
	int32_t id;
	char *label;
	bool enabled, visible, sep, submenu, checkable, checked, radio;
	struct mnode *kids;
	int nkids;
};

static struct {
	sd_bus *bus;
	struct item *it[MAXI];
	int n;
	sd_bus_slot *noc;
	/* context menu */
	int owner;            /* index of the item whose menu is shown, -1 none */
	struct mnode root;
	struct mnode *cur;    /* level shown (root or a submenu) */
	sd_bus_slot *mcall;
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct buf bufs[2];
	bool configured, frame_pending, dirty;
	int w, h, hover, press;
	double mx, my;
	int anchor_x;
	int mode;             /* 0 dbusmenu, 1 hidden icons flyout */
} t = { .owner = -1, .hover = -1, .press = -1 };

/* ---------- icons ---------- */

/* box filter from straight or premultiplied ARGB to IC x IC premultiplied */
static void scale_into(uint32_t *dst, const uint32_t *src, int w, int h, bool straight) {
	for (int y = 0; y < IC; y++)
		for (int x = 0; x < IC; x++) {
			int x0 = x * w / IC, x1 = (x + 1) * w / IC, y0 = y * h / IC, y1 = (y + 1) * h / IC;
			if (x1 <= x0) x1 = x0 + 1;
			if (y1 <= y0) y1 = y0 + 1;
			double a = 0, r = 0, g = 0, bl = 0;
			int k = 0;
			for (int j = y0; j < y1 && j < h; j++)
				for (int i = x0; i < x1 && i < w; i++, k++) {
					uint32_t p = src[j * w + i];
					double pa = (p >> 24) / 255.0, m = straight ? pa : 1;
					a += pa;
					r += ((p >> 16) & 0xff) * m;
					g += ((p >> 8) & 0xff) * m;
					bl += (p & 0xff) * m;
				}
			if (!k) k = 1;
			dst[y * IC + x] = ((uint32_t)(a / k * 255 + 0.5) << 24) |
				((uint32_t)(r / k + 0.5) << 16) | ((uint32_t)(g / k + 0.5) << 8) |
				(uint32_t)(bl / k + 0.5);
		}
}

static bool load_png(const char *file, uint32_t *dst) {
	png_image img = { .version = PNG_IMAGE_VERSION };
	if (!png_image_begin_read_from_file(&img, file)) return false;
	img.format = PNG_FORMAT_BGRA; /* little endian ARGB32, straight alpha */
	if (img.width > 1024 || img.height > 1024) { png_image_free(&img); return false; }
	uint32_t *px = malloc(PNG_IMAGE_SIZE(img));
	if (!px || !png_image_finish_read(&img, NULL, px, 0, NULL)) {
		free(px);
		png_image_free(&img);
		return false;
	}
	scale_into(dst, px, (int)img.width, (int)img.height, true);
	free(px);
	return true;
}

/* smallest PNG >= 16 px wins; falls back to the largest found */
static bool find_icon(const char *name, const char *theme_path, uint32_t *dst) {
	if (!name || !*name) return false;
	if (name[0] == '/') return load_png(name, dst);
	static const char *sizes[] = { "16x16", "22x22", "24x24", "32x32", "48x48", "64x64",
		"128x128", "256x256" };
	char pat[1024];
	if (theme_path && *theme_path) {
		snprintf(pat, sizeof(pat), "%s/%s.png", theme_path, name);
		if (load_png(pat, dst)) return true;
		for (size_t i = 0; i < sizeof(sizes) / sizeof(*sizes); i++) {
			snprintf(pat, sizeof(pat), "%s/*/%s/*/%s.png", theme_path, sizes[i], name);
			glob_t g;
			bool ok = !glob(pat, 0, NULL, &g) && load_png(g.gl_pathv[0], dst);
			globfree(&g);
			if (ok) return true;
		}
	}
	/* the desktop icon theme (PNG or SVG), pixmaps included */
	const uint32_t *px = icon_get(name, IC);
	if (!px) return false;
	memcpy(dst, px, IC * IC * 4);
	return true;
}

/* ---------- item properties ---------- */

static void set_str(char **dst, const char *s) {
	free(*dst);
	*dst = s ? strdup(s) : NULL;
}

static int read_pixmap(sd_bus_message *m, struct item *it) {
	/* a(iiay): pick the smallest image >= IC, else the biggest */
	int r = sd_bus_message_enter_container(m, 'a', "(iiay)");
	if (r < 0) return r;
	const void *best = NULL;
	int bw = 0, bh = 0;
	while (sd_bus_message_enter_container(m, 'r', "iiay") > 0) {
		int32_t w, h;
		const void *data;
		size_t len;
		sd_bus_message_read(m, "ii", &w, &h);
		if (sd_bus_message_read_array(m, 'y', &data, &len) < 0) return -1;
		sd_bus_message_exit_container(m);
		if (w <= 0 || h <= 0 || len < (size_t)w * h * 4) continue;
		bool better = !best || (bw < IC ? w > bw : (w >= IC && w < bw));
		if (better) { best = data; bw = w; bh = h; }
	}
	sd_bus_message_exit_container(m);
	if (!best) return 0;
	uint32_t *px = malloc((size_t)bw * bh * 4);
	const uint32_t *s = best;
	for (int i = 0; i < bw * bh; i++) px[i] = ntohl(s[i]);
	scale_into(it->icon, px, bw, bh, true);
	free(px);
	it->has_icon = true;
	return 1;
}

/* Stable SNI Id, never a transient bus address or an unescaped config key. */
static void item_preferences(struct item *it) {
	const char *name = it->id && *it->id ? it->id : it->icon_name;
	if (!name || !*name) name = it->title ? it->title : it->svc;
	uint64_t hash = UINT64_C(14695981039346656037);
	for (const unsigned char *s = (const unsigned char *)name; *s; s++)
		hash = (hash ^ *s) * UINT64_C(1099511628211);
	char key[32], value[48];
	snprintf(key, sizeof(key), "tray_%016llx", (unsigned long long)hash);
	if (!strcmp(key, it->key)) return;
	strcpy(it->key, key);
	themefile_conf_get(b.bar_conf, key, value, sizeof(value), "");
	int policy, rank;
	if (sscanf(value, "%d %d", &policy, &rank) == 2 && policy >= 0 && policy <= 2 &&
			rank >= 0 && rank < MAXI) { it->policy = policy; it->rank = rank; }
}

static void refresh_items(void);

static int got_props(sd_bus_message *m, void *ud, sd_bus_error *e) {
	struct item *it = ud;
	it->get = sd_bus_slot_unref(it->get);
	if (sd_bus_message_is_method_error(m, NULL)) return 0;
	if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
	bool pix = false;
	while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
		const char *k, *s;
		sd_bus_message_read(m, "s", &k);
		if (!strcmp(k, "IconPixmap")) {
			if (sd_bus_message_enter_container(m, 'v', "a(iiay)") > 0) {
				pix = read_pixmap(m, it) > 0;
				sd_bus_message_exit_container(m);
			} else sd_bus_message_skip(m, "v");
		} else if (!strcmp(k, "ItemIsMenu")) {
			int bv = 0;
			if (sd_bus_message_enter_container(m, 'v', "b") > 0) {
				sd_bus_message_read(m, "b", &bv);
				sd_bus_message_exit_container(m);
				it->is_menu = bv;
			} else sd_bus_message_skip(m, "v");
		} else {
			char **dst = !strcmp(k, "Id") ? &it->id : !strcmp(k, "Title") ? &it->title :
				!strcmp(k, "Status") ? &it->status : !strcmp(k, "IconName") ? &it->icon_name :
				!strcmp(k, "IconThemePath") ? &it->theme_path : !strcmp(k, "Menu") ? &it->menu : NULL;
			const char *sig = !strcmp(k, "Menu") ? "o" : "s";
			if (dst && sd_bus_message_enter_container(m, 'v', sig) > 0) {
				sd_bus_message_read(m, sig, &s);
				set_str(dst, s);
				sd_bus_message_exit_container(m);
			} else sd_bus_message_skip(m, "v");
		}
		sd_bus_message_exit_container(m);
	}
	/* the spec says prefer the icon name; pixmap is the fallback */
	uint32_t tmp[IC * IC];
	if (find_icon(it->icon_name, it->theme_path, tmp)) {
		memcpy(it->icon, tmp, sizeof(tmp));
		it->has_icon = true;
	} else if (!pix) it->has_icon = false;
	item_preferences(it);
	refresh_items();
	return 0;
}

static void fetch(struct item *it) {
	sd_bus_slot_unref(it->get);
	it->get = NULL;
	sd_bus_call_method_async(t.bus, &it->get, it->svc, it->path,
		"org.freedesktop.DBus.Properties", "GetAll", got_props, it, "s", SNI);
}

static int on_item_signal(sd_bus_message *m, void *ud, sd_bus_error *e) {
	fetch(ud); /* NewIcon, NewStatus, NewTitle, ...: just re-read everything */
	return 0;
}

/* ---------- watcher ---------- */

static void emit(const char *sig, const char *arg) {
	sd_bus_emit_signal(t.bus, "/StatusNotifierWatcher", WATCHER, sig, "s", arg);
}

static void item_free(struct item *it) {
	sd_bus_slot_unref(it->get);
	sd_bus_slot_unref(it->sig);
	free(it->svc); free(it->path); free(it->owner); free(it->id); free(it->title); free(it->status);
	free(it->icon_name); free(it->theme_path); free(it->menu);
	free(it);
}

static void remove_at(int i) {
	char full[512];
	snprintf(full, sizeof(full), "%s%s", t.it[i]->svc, t.it[i]->path);
	if (t.owner == i) tray_menu_close();
	else if (t.owner > i) t.owner--;
	item_free(t.it[i]);
	memmove(&t.it[i], &t.it[i + 1], (size_t)(t.n - i - 1) * sizeof(*t.it));
	t.n--;
	emit("StatusNotifierItemUnregistered", full);
	refresh_items();
}

static int m_reg_item(sd_bus_message *m, void *ud, sd_bus_error *e) {
	const char *arg, *sender = sd_bus_message_get_sender(m);
	if (sd_bus_message_read(m, "s", &arg) < 0) return -EINVAL;
	/* KDE style passes a bus name, Ayatana passes an object path on the
	 * sender's connection, Chromium and Electron pass both as "name/path" */
	char svcbuf[256];
	const char *svc = arg, *path = "/StatusNotifierItem";
	if (arg[0] == '/') { svc = sender; path = arg; }
	else if (strchr(arg, '/')) {
		size_t l = strcspn(arg, "/");
		if (l >= sizeof(svcbuf)) return -EINVAL;
		memcpy(svcbuf, arg, l);
		svcbuf[l] = 0;
		svc = svcbuf;
		path = arg + l;
	}
	if (!svc || !*svc) return -EINVAL;
	const char *owner = sender && *sender ? sender : svc;
	for (int i = 0; i < t.n; i++)
		if (!strcmp(t.it[i]->path, path) &&
				(!strcmp(t.it[i]->svc, svc) || !strcmp(t.it[i]->owner, owner)))
			return sd_bus_reply_method_return(m, "");
	if (t.n == MAXI) return sd_bus_reply_method_return(m, "");
	struct item *it = calloc(1, sizeof(*it));
	it->rank = MAXI;
	it->svc = strdup(svc);
	it->path = strdup(path);
	it->owner = strdup(owner);
	t.it[t.n++] = it;
	refresh_items();
	sd_bus_match_signal_async(t.bus, &it->sig, svc, path, SNI, NULL, on_item_signal, NULL, it);
	fetch(it);
	char full[512];
	snprintf(full, sizeof(full), "%s%s", svc, path);
	emit("StatusNotifierItemRegistered", full);
	return sd_bus_reply_method_return(m, "");
}

static int m_reg_host(sd_bus_message *m, void *ud, sd_bus_error *e) {
	return sd_bus_reply_method_return(m, "");
}

static int p_items(sd_bus *bus, const char *path, const char *iface, const char *prop,
		sd_bus_message *reply, void *ud, sd_bus_error *e) {
	int r = sd_bus_message_open_container(reply, 'a', "s");
	for (int i = 0; i < t.n && r >= 0; i++) {
		char full[512];
		snprintf(full, sizeof(full), "%s%s", t.it[i]->svc, t.it[i]->path);
		r = sd_bus_message_append(reply, "s", full);
	}
	return r < 0 ? r : sd_bus_message_close_container(reply);
}
static int p_true(sd_bus *bus, const char *path, const char *iface, const char *prop,
		sd_bus_message *reply, void *ud, sd_bus_error *e) {
	return sd_bus_message_append(reply, "b", 1);
}
static int p_ver(sd_bus *bus, const char *path, const char *iface, const char *prop,
		sd_bus_message *reply, void *ud, sd_bus_error *e) {
	return sd_bus_message_append(reply, "i", 0);
}

static const sd_bus_vtable watcher_vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", m_reg_item, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("RegisterStatusNotifierHost", "s", "", m_reg_host, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", p_items, 0, 0),
	SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", p_true, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("ProtocolVersion", "i", p_ver, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
	SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
	SD_BUS_SIGNAL("StatusNotifierHostRegistered", "", 0),
	SD_BUS_SIGNAL("StatusNotifierHostUnregistered", "", 0),
	SD_BUS_VTABLE_END
};

static int on_owner_changed(sd_bus_message *m, void *ud, sd_bus_error *e) {
	const char *name, *old, *new;
	if (sd_bus_message_read(m, "sss", &name, &old, &new) < 0 || *new) return 0;
	for (int i = t.n - 1; i >= 0; i--)
		if (!strcmp(t.it[i]->svc, name) || !strcmp(t.it[i]->owner, name)) remove_at(i);
	return 0;
}

bool tray_init(sd_bus *bus) {
	if (!bus) return false;
	t.bus = bus;
	sd_bus_add_object_vtable(bus, NULL, "/StatusNotifierWatcher", WATCHER, watcher_vtable, NULL);
	sd_bus_match_signal(bus, &t.noc, "org.freedesktop.DBus", "/org/freedesktop/DBus",
		"org.freedesktop.DBus", "NameOwnerChanged", on_owner_changed, NULL);
	int r = sd_bus_request_name(bus, WATCHER, 0);
	if (r < 0) {
		fprintf(stderr, "xde-bar: another tray watcher is running (%s), tray off\n", strerror(-r));
		return false;
	}
	/* we are the host too; tell items that appeared before us (they listen for this) */
	sd_bus_emit_signal(bus, "/StatusNotifierWatcher", WATCHER, "StatusNotifierHostRegistered", "");
	return true;
}

/* ---------- taskbar part ---------- */

/* Keep registration indexes stable for D-Bus replies and menus. */
static struct item *ordered[MAXI], *slots[MAXI];
static int allowed = MAXI, shown;

void tray_limit(int limit) {
	if (limit < 1) limit = 1;
	allowed = limit;
	int n = 0;
	for (int i = 0; i < t.n; i++) {
		struct item *it = ordered[i];
		if (it->policy == 2 || (!it->policy && (!it->status || strcmp(it->status, "Passive"))))
			slots[n++] = it;
	}
	shown = t.n > limit ? (n < limit ? n : limit - 1) : n;
	for (int i = 0; i < t.n; i++) {
		struct item *it = ordered[i];
		if (it->policy == 1 || (!it->policy && it->status && !strcmp(it->status, "Passive")))
			slots[n++] = it;
	}
}

static void place(void);
static void layout_size(void);
static void refresh_items(void) {
	for (int i = 0; i < t.n; i++) {
		int j = i;
		while (j && ordered[j - 1]->rank > t.it[i]->rank) {
			ordered[j] = ordered[j - 1];
			j--;
		}
		ordered[j] = t.it[i];
	}
	tray_limit(allowed);
	if (t.mode == 1 && t.surf) {
		t.press = -1;
		if (!t.n) tray_menu_close();
		else {
			int w = t.w, h = t.h;
			layout_size();
			if (t.w != w || t.h != h) place();
			else tray_redraw();
		}
	}
	if (panel_current() == ICONS) panel_redraw();
	draw_bar();
}

int tray_total(void) { return t.n; }
const char *tray_label(int row) {
	struct item *it = ordered[row];
	return it->id && *it->id ? it->id : it->title ? it->title : it->svc;
}
const char *tray_policy(int row) {
	const char *labels[] = { "Auto", "Hidden", "Pinned" };
	return labels[ordered[row]->policy];
}
void tray_change(int row, int step) {
	if (row < 0 || row >= t.n || row + step < 0 || row + step >= t.n) return;
	struct item *it = ordered[row];
	if (step) {
		ordered[row] = ordered[row + step];
		ordered[row + step] = it;
	} else it->policy = (it->policy + 1) % 3;
	for (int i = 0; i < t.n; i++) {
		it = ordered[i];
		if (!it->key[0] || (it->rank == i && i != row)) continue;
		it->rank = i;
		char v[32];
		snprintf(v, sizeof(v), "%d %d", it->policy, i);
		themefile_conf_set(b.bar_conf, it->key, v);
	}
	refresh_items();
}
/* write policy and rank of every item (bar.conf keeps one line per app) */
static void save_all(void) {
	for (int i = 0; i < t.n; i++) {
		struct item *it = ordered[i];
		it->rank = i;
		if (!it->key[0]) continue;
		char v[32];
		snprintf(v, sizeof(v), "%d %d", it->policy, i);
		themefile_conf_set(b.bar_conf, it->key, v);
	}
}
/* move it to sit where dst is in the order */
static void move_to(struct item *it, struct item *dst) {
	int from = -1, to = -1;
	for (int i = 0; i < t.n; i++) { if (ordered[i] == it) from = i; if (ordered[i] == dst) to = i; }
	if (from < 0 || to < 0 || from == to) return;
	if (from < to) memmove(&ordered[from], &ordered[from + 1], (to - from) * sizeof(*ordered));
	else memmove(&ordered[to + 1], &ordered[to], (from - to) * sizeof(*ordered));
	ordered[to] = it;
}
static int nhid(void) { return t.n - shown; }
static struct item *nth(bool vis, int k) {
	if (k < 0 || k >= (vis ? shown : nhid())) return NULL;
	return slots[(vis ? 0 : shown) + k];
}
/* KDE style: the arrow is always there while any icon exists */
static bool arrow(void) { return t.n > 0; }
int tray_count(void) { return shown + arrow(); }

static struct item *slot_item(int k) {
	return nth(true, k); /* k == shown is the arrow, after the icons like KDE */
}

static void blit_icon(struct canvas *c, const struct item *it, int ox, int oy) {
	if (!it->has_icon) {
		draw_letter_tile(c, ox, oy, IC, it->id ? it->id : it->svc);
		return;
	}
	paint_image(c, ox, oy, IC, IC, it->icon, IC, IC);
}

void tray_draw(struct canvas *c, int x, int top, int hover, int press) {
	for (int k = 0; k < tray_count(); k++) {
		struct item *it = slot_item(k);
		int ix = bar_vertical ? top : x + k * TRAY_W, iy = bar_vertical ? x + k * TRAY_W : top;
		bool open = it ? (t.surf && t.mode == 0 && t.owner >= 0 && t.it[t.owner] == it)
			: (t.surf && t.mode == 1);
		int tw = bar_vertical ? TILE : TRAY_W, th = bar_vertical ? TRAY_W : TILE;
		if (hover == k || open)
			paint_rrect(c, ix, iy, tw, th, 4, press == k ? b.theme.bar_press : b.theme.bar_hover);
		if (it) { blit_icon(c, it, ix + (tw - IC) / 2, iy + (th - IC) / 2); continue; }
		/* chevron: points up, down while the flyout is open */
		float cx = ix + tw / 2.0f, cy = iy + th / 2.0f, d = open ? 2.5f : -2.5f;
		paint_line(c, cx - 5, cy - d, cx, cy + d, 1.2f, b.theme.bar_fg);
		paint_line(c, cx, cy + d, cx + 5, cy - d, 1.2f, b.theme.bar_fg);
	}
}

/* ---------- dbusmenu ---------- */

static void mnode_free(struct mnode *n) {
	for (int i = 0; i < n->nkids; i++) mnode_free(&n->kids[i]);
	free(n->kids);
	free(n->label);
	memset(n, 0, sizeof(*n));
}

/* "_File" -> "File", "a__b" -> "a_b" */
static char *strip_mnemonic(const char *s) {
	char *o = malloc(strlen(s) + 1), *p = o;
	for (; *s; s++) {
		if (*s == '_') { if (s[1] == '_') *p++ = *s++; continue; }
		*p++ = *s;
	}
	*p = 0;
	return o;
}

static int read_node(sd_bus_message *m, struct mnode *n) {
	/* (ia{sv}av) */
	int r = sd_bus_message_enter_container(m, 'r', "ia{sv}av");
	if (r <= 0) return -1;
	n->enabled = n->visible = true;
	sd_bus_message_read(m, "i", &n->id);
	sd_bus_message_enter_container(m, 'a', "{sv}");
	while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
		const char *k, *s;
		int bv;
		int32_t iv;
		sd_bus_message_read(m, "s", &k);
		char type;
		const char *contents;
		sd_bus_message_peek_type(m, &type, &contents);
		if (contents && !strcmp(contents, "s") && sd_bus_message_enter_container(m, 'v', "s") > 0) {
			sd_bus_message_read(m, "s", &s);
			if (!strcmp(k, "label")) { free(n->label); n->label = strip_mnemonic(s); }
			else if (!strcmp(k, "type")) n->sep = !strcmp(s, "separator");
			else if (!strcmp(k, "children-display")) n->submenu = !strcmp(s, "submenu");
			else if (!strcmp(k, "toggle-type")) {
				n->checkable = *s != 0;
				n->radio = !strcmp(s, "radio");
			}
			sd_bus_message_exit_container(m);
		} else if (contents && !strcmp(contents, "b") && sd_bus_message_enter_container(m, 'v', "b") > 0) {
			sd_bus_message_read(m, "b", &bv);
			if (!strcmp(k, "enabled")) n->enabled = bv;
			else if (!strcmp(k, "visible")) n->visible = bv;
			sd_bus_message_exit_container(m);
		} else if (contents && !strcmp(contents, "i") && sd_bus_message_enter_container(m, 'v', "i") > 0) {
			sd_bus_message_read(m, "i", &iv);
			if (!strcmp(k, "toggle-state")) n->checked = iv == 1;
			sd_bus_message_exit_container(m);
		} else sd_bus_message_skip(m, "v");
		sd_bus_message_exit_container(m);
	}
	sd_bus_message_exit_container(m);
	sd_bus_message_enter_container(m, 'a', "v");
	while (sd_bus_message_enter_container(m, 'v', "(ia{sv}av)") > 0) {
		n->kids = realloc(n->kids, (size_t)(n->nkids + 1) * sizeof(*n->kids));
		struct mnode *k = &n->kids[n->nkids];
		memset(k, 0, sizeof(*k));
		if (read_node(m, k) < 0) { mnode_free(k); sd_bus_message_exit_container(m); break; }
		if (k->visible) n->nkids++;
		else mnode_free(k);
		sd_bus_message_exit_container(m);
	}
	sd_bus_message_exit_container(m);
	/* drop leading, trailing and doubled separators (GTK menus leave them) */
	int w = 0;
	for (int i = 0; i < n->nkids; i++) {
		bool sep = n->kids[i].sep;
		if (sep && (w == 0 || n->kids[w - 1].sep)) { mnode_free(&n->kids[i]); continue; }
		n->kids[w++] = n->kids[i];
	}
	while (w > 0 && n->kids[w - 1].sep) mnode_free(&n->kids[--w]);
	n->nkids = w;
	if (n->nkids) n->submenu = true;
	sd_bus_message_exit_container(m);
	return 0;
}

#define OCELL 40
#define OCOLS 5
#define OFOOT 36 /* "Manage icons" row under the hidden icons */
static int ocols(void) { int h = nhid(); return h < 4 ? 4 : h < OCOLS ? h : OCOLS; }
static int orows_h(void) { return nhid() ? ((nhid() + ocols() - 1) / ocols()) * OCELL : 28; }
static int ohit(double x, double y) {
	if (y >= 8 + orows_h() && y < 8 + orows_h() + OFOOT && x >= 4 && x < t.w - 4) return 1000;
	int i = (int)(x - 8) / OCELL, j = (int)(y - 8) / OCELL;
	if (x < 8 || y < 8 || i >= ocols()) return -1;
	int k = j * ocols() + i;
	return k < nhid() ? k : -1;
}

static int row_h(const struct mnode *n) { return n->sep ? MSEP : MROW; }

static void layout_size(void) {
	if (t.mode == 1) {
		t.w = ocols() * OCELL + 16;
		t.h = orows_h() + OFOOT + 12;
		return;
	}
	int w = 200, h = 2 * MPAD;
	for (int i = 0; i < t.cur->nkids; i++) {
		struct mnode *k = &t.cur->kids[i];
		h += row_h(k);
		if (k->label) {
			int tw = paint_text_width(b.font, k->label) + 40 + 40;
			if (tw > w) w = tw;
		}
	}
	if (w > 420) w = 420;
	t.w = w;
	t.h = h;
}

static int mhit(double x, double y) {
	if (t.mode == 1) return ohit(x, y);
	if (x < MPAD || x >= t.w - MPAD) return -1;
	int ry = MPAD;
	for (int i = 0; i < t.cur->nkids; i++) {
		int rh = row_h(&t.cur->kids[i]);
		if (y >= ry && y < ry + rh) return t.cur->kids[i].sep || !t.cur->kids[i].enabled ? -1 : i;
		ry += rh;
	}
	return -1;
}

static void mframe_done(void *data, struct wl_callback *cb, uint32_t tm);
static const struct wl_callback_listener mframe_listener = { .done = mframe_done };

static void mdraw(void);
static void rescale(void *d) { mdraw(); }
static void mdraw(void) {
	if (!t.surf || !t.configured || (!t.cur && t.mode == 0)) return;
	if (t.frame_pending) { t.dirty = true; return; }
	struct canvas c;
	struct buf *x = surf_buf(t.surf, t.bufs, t.w, t.h, &c);
	if (!x) { t.dirty = true; return; }
	const struct xde_theme *th = &b.theme;
	memset(x->px, 0, x->size);
	paint_rrect(&c, 0, 0, t.w, t.h, 8, th->menu_border);
	paint_rrect(&c, 1, 1, t.w - 2, t.h - 2, 7, th->menu_bg);
	int asc = b.font ? b.font->ascent : 10, ry = MPAD, lx = 16;
	for (int i = 0; t.mode == 0 && i < t.cur->nkids; i++) if (t.cur->kids[i].checkable) lx = 40;
	if (t.mode == 1) {
		for (int k = 0; k < nhid(); k++) {
			int cx = 8 + (k % ocols()) * OCELL, cy = 8 + (k / ocols()) * OCELL;
			if (t.hover == k) paint_rrect(&c, cx + 2, cy + 2, OCELL - 4, OCELL - 4, 4, th->menu_sel);
			blit_icon(&c, nth(false, k), cx + (OCELL - IC) / 2, cy + (OCELL - IC) / 2);
		}
		if (!nhid()) paint_text(&c, b.font, "No hidden icons", 16, 8 + 14 + asc / 2, t.w - 8, th->bar_fg2);
		int fy = 8 + orows_h();
		paint_fill(&c, 8, fy, t.w - 16, 1, premul(th->menu_border, 1));
		if (t.hover == 1000) paint_rrect(&c, 4, fy + 3, t.w - 8, OFOOT - 4, 4, th->menu_sel);
		paint_text(&c, b.font, "Manage icons", 16, fy + OFOOT / 2 + asc / 2, t.w - 8, th->bar_fg);
	}
	for (int i = 0; t.mode == 0 && i < t.cur->nkids; i++) {
		struct mnode *k = &t.cur->kids[i];
		if (k->sep) {
			paint_fill(&c, MPAD + 8, ry + MSEP / 2, t.w - 2 * MPAD - 16, 1, premul(th->menu_border, 1));
			ry += MSEP;
			continue;
		}
		if (t.hover == i) paint_rrect(&c, MPAD, ry + 2, t.w - 2 * MPAD, MROW - 4, 4, th->menu_sel);
		uint32_t fg = k->enabled ? th->bar_fg : th->bar_fg2;
		int cy = ry + MROW / 2;
		if (k->checkable && k->checked) {
			if (k->radio) paint_rrect(&c, 18 - 3, cy - 3, 6, 6, 3, fg);
			else {
				paint_line(&c, 13, cy, 16.5f, cy + 3.5f, 1.4f, fg);
				paint_line(&c, 16.5f, cy + 3.5f, 23, cy - 4, 1.4f, fg);
			}
		}
		if (k->label) paint_text(&c, b.font, k->label, lx, cy + asc / 2 - 1, t.w - 28, fg);
		if (k->submenu) {
			int ax = t.w - 20;
			paint_line(&c, ax - 2, cy - 4, ax + 2, cy, 1.2f, fg);
			paint_line(&c, ax + 2, cy, ax - 2, cy + 4, 1.2f, fg);
		}
		ry += MROW;
	}
	hidpi_attach(t.surf, x->wl, t.w, t.h);
	struct wl_callback *cb = wl_surface_frame(t.surf);
	wl_callback_add_listener(cb, &mframe_listener, NULL);
	t.frame_pending = true;
	wl_surface_commit(t.surf);
	x->busy = true;
	t.dirty = false;
}

static void mframe_done(void *data, struct wl_callback *cb, uint32_t tm) {
	wl_callback_destroy(cb);
	t.frame_pending = false;
	if (t.dirty) mdraw();
}

static void mls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial,
		uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(s, serial);
	t.configured = true;
	mdraw();
}
static void mls_closed(void *d, struct zwlr_layer_surface_v1 *s) { tray_menu_close(); }
static const struct zwlr_layer_surface_v1_listener mls_listener = {
	.configure = mls_configure, .closed = mls_closed,
};

static void place(void) {
	layout_size();
	/* centered on the icon along the bar, 12 px off the bar edge */
	int len = bar_vertical ? b.h : b.w, size = bar_vertical ? t.h : t.w;
	int far = len - (t.anchor_x + size / 2);
	if (far < 12) far = 12;
	if (far > len - size - 12) far = len - size - 12;
	if (far < 0) far = 0;
	zwlr_layer_surface_v1_set_size(t.ls, t.w, t.h);
	popup_anchor(t.ls, true);
	if (bar_vertical) bar_margin(t.ls, 12, 12, far, 12);
	else bar_margin(t.ls, 12, far, 12, 12);
	t.configured = false;
	t.hover = -1;
	wl_surface_commit(t.surf);
}

static void open_surface(void) {
	if (!t.surf) {
		if (menu_is_open()) menu_close();
		if (qs_is_open()) qs_close();
		t.surf = wl_compositor_create_surface(b.comp);
		hidpi_add(t.surf, rescale, NULL);
		t.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, t.surf, NULL,
			ZWLR_LAYER_SHELL_V1_LAYER_TOP, "xde-traymenu");
		zwlr_layer_surface_v1_add_listener(t.ls, &mls_listener, NULL);
		zwlr_layer_surface_v1_set_keyboard_interactivity(t.ls,
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
		t.frame_pending = t.dirty = false;
	}
	place();
	draw_bar();
}

static void show_menu(void) {
	if (!t.root.nkids) return;
	t.cur = &t.root;
	t.mode = 0;
	open_surface();
}

static int got_layout(sd_bus_message *m, void *ud, sd_bus_error *e) {
	t.mcall = sd_bus_slot_unref(t.mcall);
	if (sd_bus_message_is_method_error(m, NULL) || t.owner < 0) { t.owner = -1; draw_bar(); return 0; }
	uint32_t rev;
	sd_bus_message_read(m, "u", &rev);
	mnode_free(&t.root);
	if (read_node(m, &t.root) < 0 || !t.root.nkids) { t.owner = -1; draw_bar(); return 0; }
	show_menu();
	return 0;
}

static void get_layout(void) {
	struct item *it = t.it[t.owner];
	sd_bus_slot_unref(t.mcall);
	t.mcall = NULL;
	sd_bus_message *m = NULL;
	if (sd_bus_message_new_method_call(t.bus, &m, it->svc, it->menu, DBM, "GetLayout") < 0) return;
	sd_bus_message_append(m, "ii", 0, -1);
	sd_bus_message_append_strv(m, NULL);
	sd_bus_call_async(t.bus, &t.mcall, m, got_layout, NULL, 2000000);
	sd_bus_message_unref(m);
}

static int about_done(sd_bus_message *m, void *ud, sd_bus_error *e) {
	t.mcall = sd_bus_slot_unref(t.mcall);
	if (t.owner >= 0) get_layout(); /* error or not, the layout is what matters */
	return 0;
}

static void open_menu(int idx, int cx) {
	struct item *it = t.it[idx];
	tray_menu_close();
	if (!it->menu || !*it->menu || !strcmp(it->menu, "/")) {
		/* no dbusmenu exported: let the app pop its own */
		sd_bus_call_method_async(t.bus, NULL, it->svc, it->path, SNI, "ContextMenu", NULL, NULL,
			"ii", cx, 0);
		return;
	}
	t.owner = idx;
	t.anchor_x = cx;
	/* Qt and libdbusmenu fill some menus lazily on AboutToShow */
	sd_bus_call_method_async(t.bus, &t.mcall, it->svc, it->menu, DBM, "AboutToShow",
		about_done, NULL, "i", 0);
	draw_bar();
}

static int activate_done(sd_bus_message *m, void *ud, sd_bus_error *e) {
	int idx = (int)(intptr_t)ud;
	/* items that do not implement Activate get their menu instead */
	if (sd_bus_message_is_method_error(m, NULL) && idx < t.n) open_menu(idx, t.anchor_x);
	return 0;
}

static int index_of(struct item *it) {
	for (int i = 0; i < t.n; i++) if (t.it[i] == it) return i;
	return -1;
}

static void item_click(struct item *it, int button, int cx) {
	if (!it) return;
	int idx = index_of(it);
	if (t.owner == idx && t.surf) { tray_menu_close(); return; }
	t.anchor_x = cx;
	if (button == TRAY_RIGHT || (button == TRAY_LEFT && it->is_menu)) open_menu(idx, cx);
	else if (button == TRAY_MIDDLE)
		sd_bus_call_method_async(t.bus, NULL, it->svc, it->path, SNI, "SecondaryActivate",
			NULL, NULL, "ii", cx, 0);
	else
		sd_bus_call_method_async(t.bus, NULL, it->svc, it->path, SNI, "Activate",
			activate_done, (void *)(intptr_t)idx, "ii", cx, 0);
}

void tray_click(int k, int button, int cx) {
	struct item *it = slot_item(k);
	if (it) { item_click(it, button, cx); return; }
	if (t.surf && t.mode == 1) { tray_menu_close(); return; }
	tray_menu_close();
	if (button == TRAY_RIGHT) { panel_toggle(ICONS); return; }
	if (button != TRAY_LEFT) return;
	t.mode = 1;
	t.anchor_x = cx;
	open_surface();
}

/* drag on the bar: onto another icon reorders (and pins it), onto the
 * chevron or off the bar into the screen hides it behind the chevron */
void tray_drop(int from, int to) {
	struct item *it = slot_item(from);
	if (!it) return;
	struct item *dst = to >= 0 ? slot_item(to) : NULL;
	if (dst == it) return;
	if (dst) { move_to(it, dst); it->policy = 2; }
	else it->policy = 1;
	save_all();
	refresh_items();
}

void tray_scroll(int k, double delta) {
	struct item *it = slot_item(k);
	if (it)
		sd_bus_call_method_async(t.bus, NULL, it->svc, it->path, SNI, "Scroll", NULL, NULL,
			"is", (int32_t)(-delta * 12), "vertical");
}

bool tray_menu_open(void) { return t.surf != NULL; }
bool tray_owns(struct wl_surface *s) { return s && s == t.surf; }

void tray_menu_close(void) {
	sd_bus_slot_unref(t.mcall);
	t.mcall = NULL;
	t.owner = -1;
	mnode_free(&t.root);
	t.cur = NULL;
	t.mode = 0;
	if (!t.surf) { draw_bar(); return; }
	if (b.ptr_surf == t.surf) b.ptr_surf = NULL;
	zwlr_layer_surface_v1_destroy(t.ls);
	hidpi_del(t.surf);
	wl_surface_destroy(t.surf);
	t.surf = NULL;
	t.ls = NULL;
	shm_bufs_free(t.bufs);
	t.bufs[0].busy = t.bufs[1].busy = false;
	t.hover = t.press = -1;
	draw_bar();
}

void tray_motion(double x, double y) {
	t.mx = x; t.my = y;
	int h = mhit(x, y);
	if (h != t.hover) { t.hover = h; mdraw(); }
}
void tray_leave(void) {
	if (t.hover != -1) { t.hover = -1; mdraw(); }
}
void tray_button(bool pressed, int button, uint32_t time) {
	int h = mhit(t.mx, t.my);
	if (pressed) { t.press = h; return; }
	if (t.mode == 1) {
		if (h == 1000 && t.press == 1000) { tray_menu_close(); panel_toggle(ICONS); return; }
		if (t.press >= 0 && t.press < 1000 && h != t.press) {
			/* drag in the flyout: onto another hidden icon reorders, out of
			 * the flyout (onto the taskbar) shows it on the bar */
			struct item *it = nth(false, t.press);
			bool out = t.mx < 0 || t.my < 0 || t.mx >= t.w || t.my >= t.h;
			if (it && h >= 0 && h < 1000) move_to(it, nth(false, h));
			else if (it && out) it->policy = 2;
			else return;
			save_all();
			if (out) tray_menu_close();
			refresh_items();
			return;
		}
		if (h >= 0 && h < 1000 && h == t.press) {
			struct item *it = nth(false, h);
			int cx = t.anchor_x;
			tray_menu_close();
			item_click(it, button, cx);
		}
		return;
	}
	if (h < 0 || h != t.press || !t.cur || t.owner < 0) return;
	struct mnode *k = &t.cur->kids[h];
	if (k->submenu && k->nkids) { t.cur = k; place(); return; }
	struct item *it = t.it[t.owner];
	sd_bus_message *m = NULL;
	if (sd_bus_message_new_method_call(t.bus, &m, it->svc, it->menu, DBM, "Event") >= 0) {
		sd_bus_message_append(m, "isvu", k->id, "clicked", "i", 0, time);
		sd_bus_send(t.bus, m, NULL);
		sd_bus_message_unref(m);
	}
	tray_menu_close();
}

void tray_redraw(void) { if (t.surf) mdraw(); }

/* test hook: one line per visible item and the open menu rows */
void tray_dump(FILE *f, int x0, int cy) {
	fprintf(f, "tray\t%d\n", tray_count());
	for (int k = 0; k < tray_count(); k++) {
		struct item *it = slot_item(k);
		if (!it) { fprintf(f, "ti\t%d\t%d\t%d\t^\thidden\t1\n", k, x0 + k * TRAY_W + TRAY_W / 2, cy); continue; }
		fprintf(f, "ti\t%d\t%d\t%d\t%s\t%s\t%d\n", k, x0 + k * TRAY_W + TRAY_W / 2, cy,
			it->id ? it->id : "?", it->title ? it->title : "?", it->has_icon);
	}
	if (t.surf && t.mode == 1) {
		fprintf(f, "to\t%d\t%d\t%d\n", t.w, t.h, nhid());
		for (int k = 0; k < nhid(); k++) {
			struct item *it = nth(false, k);
			fprintf(f, "toi\t%d\t%d\t%d\t%s\t%d\n", k, 8 + (k % ocols()) * OCELL + OCELL / 2,
				8 + (k / ocols()) * OCELL + OCELL / 2, it->id ? it->id : "?", it->has_icon);
		}
	}
	if (t.surf && t.mode == 0 && t.cur) {
		int ry = MPAD;
		fprintf(f, "tm\t%d\t%d\t%d\n", t.w, t.h, t.cur->nkids);
		for (int i = 0; i < t.cur->nkids; i++) {
			struct mnode *k = &t.cur->kids[i];
			fprintf(f, "tr\t%d\t%d\t%s\t%d\t%d\n", i, ry + row_h(k) / 2,
				k->sep ? "---" : k->label ? k->label : "", k->submenu, k->checked);
			ry += row_h(k);
		}
	}
}
