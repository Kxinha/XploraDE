/* Calendar, notification history and taskbar preferences share one transient
 * surface. No persistent buffers, timers or extra connections. */
#include <time.h>
#include "shell.h"
#include "tray.h"

#define WIDTH 352
#define HEIGHT 368
#define ROW 30
#define HISTORY_MAX 24
#define PAGE 4

struct notice {
	uint32_t id;
	char app[64], title[160], body[320];
};
static struct notice history[HISTORY_MAX];
static int count;
static bool unread;
static struct {
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct wl_callback *frame;
	struct buf bufs[2];
	int kind, hover, press, offset;
	bool ready, dirty;
} p;

bool panel_unread(void) { return unread; }
int panel_current(void) { return p.kind; }
bool panel_owns(struct wl_surface *s) { return s && s == p.surf; }

static int max_offset(void) {
	int n = p.kind == ICONS ? tray_total() - MODULES : count - PAGE;
	return n > 0 ? n : 0;
}

void panel_forget(uint32_t id) {
	for (int i = 0; i < count; i++) if (history[i].id == id) {
		count--;
		memmove(history + i, history + i + 1, (count - i) * sizeof(*history));
		history[count] = (struct notice){0};
		if (!count && unread) { unread = false; draw_bar(); }
		if (p.kind == HISTORY) panel_redraw();
		return;
	}
}

void panel_record(uint32_t id, const char *app, const char *title, const char *body) {
	panel_forget(id);
	if (count < HISTORY_MAX) count++;
	memmove(history + 1, history, (count - 1) * sizeof(*history));
	struct notice *n = history;
	n->id = id;
	snprintf(n->app, sizeof(n->app), "%s", app);
	snprintf(n->title, sizeof(n->title), "%s", title);
	snprintf(n->body, sizeof(n->body), "%s", body);
	n->body[strcspn(n->body, "\r\n")] = 0;
	if (p.kind == HISTORY) { p.offset = 0; panel_redraw(); }
	else if (!unread) { unread = true; draw_bar(); }
}

static void label(struct canvas *c, const char *s, int x, int y, int end, bool large) {
	struct fcft_font *f = large ? b.font_big : b.font;
	paint_text(c, f, s, x, y + (large ? 5 : 4), end, large ? b.theme.bar_fg : b.theme.bar_fg2);
}

static void button(struct canvas *c, int id, int x, int y, int w, const char *s) {
	paint_rrect(c, x, y, w, 28, 5, b.theme.menu_field);
	if (p.hover == id) paint_rrect(c, x, y, w, 28, 5, b.theme.menu_sel);
	paint_text(c, b.font, s, x + (w - paint_text_width(b.font, s)) / 2, y + 18, x + w, b.theme.bar_fg);
}

static void calendar(struct canvas *c) {
	time_t now = time(NULL);
	struct tm today, month;
	localtime_r(&now, &today);
	month = today;
	month.tm_hour = 12;
	month.tm_isdst = -1;
	month.tm_mday = 1;
	month.tm_mon += p.offset;
	mktime(&month);
	char title[64];
	strftime(title, sizeof(title), "%B %Y", &month);
	label(c, title, 18, 28, 190, true);
	button(c, 1, 194, 14, 64, "Today");
	button(c, 2, 264, 14, 32, "<");
	button(c, 3, 302, 14, 32, ">");
	const char *week[] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
	for (int i = 0; i < 7; i++)
		label(c, week[i], 38 + i * 46 - paint_text_width(b.font, week[i]) / 2, 70, WIDTH, false);
	int first = month.tm_wday;
	month.tm_mon++;
	month.tm_mday = 0;
	mktime(&month);
	for (int day = 1; day <= month.tm_mday; day++) {
		int i = first + day - 1, x = 38 + i % 7 * 46, y = 106 + i / 7 * 44;
		bool current = !p.offset && day == today.tm_mday;
		if (current) paint_rrect(c, x - 17, y - 17, 34, 34, 17, b.theme.accent);
		char num[12];
		snprintf(num, sizeof(num), "%d", day);
		paint_text(c, b.font_big, num, x - paint_text_width(b.font_big, num) / 2,
			y + 5, WIDTH, current ? 0xffffffff : b.theme.bar_fg);
	}
}

static void pager(struct canvas *c) {
	if (max_offset() == 0) return;
	button(c, 4, 266, 326, 32, "<");
	button(c, 5, 302, 326, 32, ">");
	char range[48];
	int size = p.kind == ICONS ? MODULES : PAGE;
	snprintf(range, sizeof(range), "%d - %d of %d", p.offset + 1, p.offset + size, max_offset() + size);
	label(c, range, 158, 340, 264, false);
}

static void notifications(struct canvas *c) {
	label(c, "Notifications", 18, 28, 232, true);
	if (!count) { label(c, "No notifications", 128, 176, WIDTH, false); return; }
	button(c, 1, 254, 14, 80, "Clear all");
	for (int i = 0; i < PAGE && i + p.offset < count; i++) {
		struct notice *n = &history[i + p.offset];
		int y = 52 + i * 68;
		paint_rrect(c, 12, y, WIDTH - 24, 64, 6, b.theme.menu_field);
		label(c, n->app, 24, y + 13, 296, false);
		label(c, n->title, 24, y + 31, 296, true);
		label(c, n->body, 24, y + 49, 326, false);
		button(c, 10 + i, 300, y + 4, 32, "×");
	}
	pager(c);
}

static void preferences(struct canvas *c) {
	static const char *names[] = { "Start", "Windows", "Desktops", "System tray", "Bluetooth",
		"Network", "Sound", "Date and time", "Notifications" };
	bool icons = p.kind == ICONS;
	label(c, icons ? "Tray icons" : "Taskbar", 18, 28, 190, true);
	button(c, 1, 210, 14, 124, icons ? "Back to taskbar" : "Manage tray icons");
	int total = icons ? tray_total() : MODULES;
	if (!total) label(c, "No tray icons running", 110, 176, WIDTH, false);
	for (int i = 0; i < MODULES && i + p.offset < total; i++) {
		int y = 52 + i * ROW, row = p.offset + i, id = 10 + 3 * i;
		int m = bar_order[i];
		label(c, icons ? tray_label(row) : names[m], 18, y + 14, 176, true);
		button(c, id, 184, y, 74, icons ? tray_policy(row) : bar_hidden[m] ? "Hidden" : "Shown");
		if (row) button(c, id + 1, 264, y, 32, "<");
		if (row + 1 < total) button(c, id + 2, 302, y, 32, ">");
	}
	if (icons) {
		label(c, "Auto / Hidden / Pinned", 18, 340, 156, false);
		pager(c);
	} else {
		static const char *al[] = { "Align: Center", "Align: Left", "Start left" };
		static const char *po[] = { "Edge: Bottom", "Edge: Top", "Edge: Left", "Edge: Right" };
		button(c, 2, 18, 326, 140, al[bar_align]);
		button(c, 3, 166, 326, 168, po[bar_pos]);
	}
}

static void done(void *data, struct wl_callback *cb, uint32_t time) {
	wl_callback_destroy(cb);
	p.frame = NULL;
	if (p.dirty) panel_redraw();
}
static const struct wl_callback_listener frame_listener = { .done = done };

static void rescale(void *d) { panel_redraw(); }
void panel_redraw(void) {
	if (!p.ready) return;
	if (p.frame) { p.dirty = true; return; }
	struct canvas c;
	struct buf *buf = surf_buf(p.surf, p.bufs, WIDTH, HEIGHT, &c);
	if (!buf) return;
	memset(buf->px, 0, buf->size);
	paint_rrect(&c, 0, 0, WIDTH, HEIGHT, 10, b.theme.menu_border);
	paint_rrect(&c, 1, 1, WIDTH - 2, HEIGHT - 2, 9, b.theme.menu_bg);
	if (p.kind != CALENDAR && p.offset > max_offset()) p.offset = max_offset();
	if (p.kind == CALENDAR) calendar(&c);
	else if (p.kind == HISTORY) notifications(&c);
	else preferences(&c);
	hidpi_attach(p.surf, buf->wl, WIDTH, HEIGHT);
	p.frame = wl_surface_frame(p.surf);
	wl_callback_add_listener(p.frame, &frame_listener, NULL);
	wl_surface_commit(p.surf);
	buf->busy = true;
	p.dirty = false;
}

static void configure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(ls, serial);
	p.ready = true;
	panel_redraw();
}
static void closed(void *d, struct zwlr_layer_surface_v1 *ls) { panel_close(); }
static const struct zwlr_layer_surface_v1_listener listener = { .configure = configure, .closed = closed };

void panel_close(void) {
	if (!p.surf) return;
	bool center = p.kind == HISTORY;
	if (b.ptr_surf == p.surf) b.ptr_surf = NULL;
	if (b.kb_surf == p.surf) b.kb_surf = NULL;
	if (p.frame) wl_callback_destroy(p.frame);
	zwlr_layer_surface_v1_destroy(p.ls);
	hidpi_del(p.surf);
	wl_surface_destroy(p.surf);
	shm_bufs_free(p.bufs);
	memset(&p, 0, sizeof(p));
	if (center) notify_center(false);
	draw_bar();
}

void panel_toggle(int kind) {
	bool same = kind == p.kind;
	panel_close();
	if (same) return;
	if (menu_is_open()) menu_close();
	if (qs_is_open()) qs_close();
	if (tray_menu_open()) tray_menu_close();
	p.kind = kind;
	if (kind == HISTORY) { unread = false; notify_center(true); }
	p.surf = wl_compositor_create_surface(b.comp);
	hidpi_add(p.surf, rescale, NULL);
	const char *name = kind == CALENDAR ? "xde-calendar" : kind == HISTORY ? "xde-center" : "xde-customize";
	p.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, p.surf, b.active_output,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, name);
	zwlr_layer_surface_v1_add_listener(p.ls, &listener, NULL);
	zwlr_layer_surface_v1_set_size(p.ls, WIDTH, HEIGHT);
	popup_anchor(p.ls, true);
	zwlr_layer_surface_v1_set_keyboard_interactivity(p.ls,
		ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND);
	wl_surface_commit(p.surf);
	draw_bar();
}

static int hit(int x, int y) {
	if (x < 0 || x >= 334) return 0;
	if (y >= 14 && y < 42) {
		if (p.kind == CALENDAR) return x < 194 ? 0 : x < 262 ? 1 : x < 300 ? 2 : 3;
		return x >= (p.kind == HISTORY ? 254 : 210);
	}
	if (p.kind == CALENDAR) return 0;
	if (y >= 326 && y < 354) {
		if (p.kind == CUSTOMIZE) return x >= 18 && x < 158 ? 2 : x >= 166 ? 3 : 0;
		return max_offset() && x >= 266 ? (x < 300 ? 4 : 5) : 0;
	}
	if (y < 52 || y >= 324) return 0;
	if (p.kind == HISTORY) return x >= 300 && (y - 52) % 68 < 34 ? 10 + (y - 52) / 68 : 0;
	if (x < 184 || (y - 52) % ROW >= 28) return 0;
	return 10 + 3 * ((y - 52) / ROW) + (x < 262 ? 0 : x < 300 ? 1 : 2);
}
void panel_motion(double x, double y) {
	int h = hit(x, y);
	if (h != p.hover) { p.hover = h; panel_redraw(); }
}

void panel_scroll(double delta) {
	if (p.kind == CUSTOMIZE) return;
	int next = p.offset + (delta < 0 ? -1 : 1);
	if (p.kind == CALENDAR ? (next < -1200 || next > 1200) : (next < 0 || next > max_offset())) return;
	p.offset = next;
	panel_redraw();
}

void panel_button(bool pressed) {
	int id = p.hover;
	if (pressed) { p.press = id; return; }
	if (!id || id != p.press) return;
	p.press = 0;
	if (p.kind == CALENDAR) {
		if (id == 1) p.offset = 0;
		else { panel_scroll(id == 2 ? -1 : 1); return; }
	} else if (id == 4 || id == 5) {
		panel_scroll(id == 4 ? -1 : 1);
		return;
	} else if (p.kind == HISTORY) {
		if (id == 1) while (count) notify_dismiss(history[count - 1].id);
		else if (id >= 10 && id - 10 + p.offset < count) notify_dismiss(history[id - 10 + p.offset].id);
	} else if (id == 1) {
		p.kind = p.kind == ICONS ? CUSTOMIZE : ICONS;
		p.offset = 0;
	} else if (id == 2) {
		bar_align = (bar_align + 1) % 3;
		bar_save();
	} else if (id == 3) {
		bar_pos = (bar_pos + 1) % 4;
		bar_vertical = bar_pos >= 2;
		bar_save(); /* recreates the bars, which closes this panel */
		return;
	} else if (id >= 10) {
		int i = (id - 10) / 3, action = (id - 10) % 3;
		int step = action == 1 ? -1 : action == 2 ? 1 : 0;
		if (p.kind == ICONS) tray_change(i + p.offset, step);
		else if (i + step >= 0 && i + step < MODULES) {
			int m = bar_order[i];
			if (!step) bar_hidden[m] = !bar_hidden[m];
			else { bar_order[i] = bar_order[i + step]; bar_order[i + step] = m; }
			bar_save();
		}
	}
	panel_redraw();
}

void panel_dump(FILE *f) {
	fprintf(f, "panel\t%d\t%d\t%d\t%d\n", p.kind, p.offset, count, unread);
}
