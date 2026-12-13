/* org.freedesktop.Notifications server (Desktop Notifications spec 1.3) living in
 * the xde-bar process. sd-bus, single threaded, driven by the bar's poll loop.
 * Toasts are one layer-shell surface (overlay, bottom right) drawn with pixman. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include "shell.h"

#define TW 364          /* toast width (Win11 toasts are ~364 px) */
#define TGAP 8
#define TPAD 16
#define MAXSHOW 3
#define MAXACT 3
#define DEFAULT_MS 5000
#define BTN_H 32

struct toast {
	uint32_t id;
	char *app, *summary, *body;
	char *act_key[MAXACT], *act_label[MAXACT];
	int nact;
	bool has_default;
	uint8_t urgency;
	int32_t timeout_ms;      /* resolved: 0 = never */
	uint64_t expire_at;      /* CLOCK_MONOTONIC ms, 0 = never */
	char *lines[3];          /* wrapped body */
	int nlines, h;           /* layout */
	struct toast *next;
};

static struct {
	sd_bus *bus;
	bool noserver;
	struct toast *list;      /* newest first */
	uint32_t next_id;
	int tfd;
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	struct buf bufs[2];
	bool configured, frame_pending, dirty;
	int w, h;
	double mx, my;
	bool hovered;
	int press_kind, press_idx; uint32_t press_id; /* what the button went down on */
	struct fcft_font *f14b, *f13;
} n = { .next_id = 1, .tfd = -1 };

static uint64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---------- layout ---------- */

static void wrap_body(struct toast *t) {
	for (int i = 0; i < t->nlines; i++) free(t->lines[i]);
	t->nlines = 0;
	const char *s = t->body;
	int maxw = TW - 2 * TPAD;
	while (s && *s && t->nlines < 3) {
		while (*s == ' ') s++;
		/* longest prefix that fits, broken at a space when possible */
		size_t len = strcspn(s, "\n"), best = 0, lastsp = 0;
		char buf[512];
		for (size_t i = 1; i <= len && i < sizeof(buf) - 4; i++) {
			if ((s[i] & 0xc0) == 0x80) continue;
			memcpy(buf, s, i);
			buf[i] = 0;
			if (paint_text_width(n.f13, buf) > maxw) break;
			best = i;
			if (s[i] == ' ' || i == len) lastsp = i;
		}
		if (best == 0) break;
		size_t take = (best < len && lastsp) ? lastsp : best;
		bool last = t->nlines == 2 && take < len;
		char *line = malloc(take + 4);
		memcpy(line, s, take);
		line[take] = 0;
		if (last) {
			/* third line and still more text: ellipsize */
			while (take > 0 && paint_text_width(n.f13, line) + 12 > maxw) {
				do take--; while (take > 0 && (line[take] & 0xc0) == 0x80);
				line[take] = 0;
			}
			strcat(line, "…");
		}
		t->lines[t->nlines++] = line;
		s += take;
		if (*s == '\n') s++;
	}
	t->h = TPAD + 20 /* app row */ + 8 + 20 /* summary */ + t->nlines * 18 + TPAD;
	int visible_acts = t->nact;
	if (visible_acts) t->h += 8 + BTN_H;
}

static int visible(struct toast **out) {
	int k = 0;
	for (struct toast *t = n.list; t && k < MAXSHOW; t = t->next) out[k++] = t;
	return k;
}

/* Toast i (0 = newest) sits at the bottom; older ones stack upward. */
static int stack_h(void) {
	struct toast *v[MAXSHOW];
	int k = visible(v), h = 0;
	for (int i = 0; i < k; i++) h += v[i]->h + (i ? TGAP : 0);
	return h;
}

static int toast_y(struct toast **v, int k, int i) {
	int y = n.h;
	for (int j = 0; j <= i; j++) y -= v[j]->h + (j ? TGAP : 0);
	(void)k;
	return y;
}

enum { HIT_NONE, HIT_BODY, HIT_CLOSE, HIT_ACTION };

static int hit(double x, double y, struct toast **ht, int *aidx) {
	struct toast *v[MAXSHOW];
	int k = visible(v);
	for (int i = 0; i < k; i++) {
		int ty = toast_y(v, k, i);
		if (y < ty || y >= ty + v[i]->h) continue;
		*ht = v[i];
		if (x >= TW - 40 && y < ty + 40) return HIT_CLOSE;
		if (v[i]->nact) {
			int by = ty + v[i]->h - TPAD - BTN_H;
			int bw = (TW - 2 * TPAD - (v[i]->nact - 1) * 8) / v[i]->nact;
			for (int a = 0; a < v[i]->nact; a++) {
				int bx = TPAD + a * (bw + 8);
				if (x >= bx && x < bx + bw && y >= by && y < by + BTN_H) {
					*aidx = a;
					return HIT_ACTION;
				}
			}
		}
		return HIT_BODY;
	}
	return HIT_NONE;
}

/* ---------- drawing ---------- */

static void nframe_done(void *data, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener nframe_listener = { .done = nframe_done };

static void draw_close(struct canvas *c, int cx, int cy, uint32_t color) {
	paint_line(c, cx - 4.5f, cy - 4.5f, cx + 4.5f, cy + 4.5f, 1.0f, color);
	paint_line(c, cx - 4.5f, cy + 4.5f, cx + 4.5f, cy - 4.5f, 1.0f, color);
}

static void draw(void) {
	if (!n.surf || !n.configured) return;
	if (n.frame_pending) { n.dirty = true; return; }
	struct buf *x = shm_buf(n.bufs, n.w, n.h);
	if (!x) { n.dirty = true; return; }
	struct canvas c = { x->px, n.w, n.h };
	const struct xde_theme *th = &b.theme;
	memset(c.px, 0, (size_t)n.w * n.h * 4);
	struct toast *v[MAXSHOW];
	int k = visible(v);
	struct toast *ht = NULL;
	int aidx = -1;
	int hk = n.hovered ? hit(n.mx, n.my, &ht, &aidx) : HIT_NONE;
	int asc13 = n.f13 ? n.f13->ascent : 11, asc12 = b.font ? b.font->ascent : 10;
	int asc14 = n.f14b ? n.f14b->ascent : 12;
	for (int i = 0; i < k; i++) {
		struct toast *t = v[i];
		int ty = toast_y(v, k, i);
		bool crit = t->urgency == 2;
		paint_rrect(&c, 0, ty, TW, t->h, 8, crit ? th->accent : th->menu_border);
		paint_rrect(&c, 1, ty + 1, TW - 2, t->h - 2, 7, th->menu_bg);
		if (hk == HIT_BODY && ht == t && t->has_default)
			paint_rrect(&c, 1, ty + 1, TW - 2, t->h - 2, 7, th->menu_sel);
		int y = ty + TPAD;
		draw_app_icon(&c, TPAD, y + 1, 16, t->app && *t->app ? t->app : "?", NULL);
		paint_text(&c, b.font, t->app, TPAD + 24, y + 9 + asc12 / 2, TW - 48, th->bar_fg2);
		if (ht == t && hk == HIT_CLOSE) paint_rrect(&c, TW - 40, ty + 8, 32, 32, 4, th->menu_sel);
		/* close is always drawn; Win11 shows it on hover but touch users need it */
		draw_close(&c, TW - 24, ty + 24, ht == t ? th->bar_fg : th->bar_fg2);
		y += 28;
		paint_text(&c, n.f14b, t->summary, TPAD, y + asc14, TW - TPAD, th->bar_fg);
		y += 20;
		for (int l = 0; l < t->nlines; l++) {
			paint_text(&c, n.f13, t->lines[l], TPAD, y + asc13 + 2, TW - TPAD, th->bar_fg2);
			y += 18;
		}
		if (t->nact) {
			int by = ty + t->h - TPAD - BTN_H;
			int bw = (TW - 2 * TPAD - (t->nact - 1) * 8) / t->nact;
			for (int a = 0; a < t->nact; a++) {
				int bx = TPAD + a * (bw + 8);
				paint_rrect(&c, bx, by, bw, BTN_H, 4, th->menu_field_border);
				paint_rrect(&c, bx + 1, by + 1, bw - 2, BTN_H - 2, 3, th->menu_field);
				if (ht == t && hk == HIT_ACTION && aidx == a)
					paint_rrect(&c, bx + 1, by + 1, bw - 2, BTN_H - 2, 3, th->menu_sel);
				int lw = paint_text_width(b.font, t->act_label[a]);
				if (lw > bw - 12) lw = bw - 12;
				paint_text(&c, b.font, t->act_label[a], bx + (bw - lw) / 2,
					by + BTN_H / 2 + asc12 / 2 - 1, bx + bw - 6, th->bar_fg);
			}
		}
	}
	wl_surface_attach(n.surf, x->wl, 0, 0);
	wl_surface_damage_buffer(n.surf, 0, 0, n.w, n.h);
	struct wl_callback *cb = wl_surface_frame(n.surf);
	wl_callback_add_listener(cb, &nframe_listener, NULL);
	n.frame_pending = true;
	wl_surface_commit(n.surf);
	x->busy = true;
	n.dirty = false;
}

static void nframe_done(void *data, struct wl_callback *cb, uint32_t t) {
	wl_callback_destroy(cb);
	n.frame_pending = false;
	if (n.dirty) draw();
}

void notify_redraw(void) {
	if (!n.surf) return;
	draw();
}

static void nls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial,
		uint32_t w, uint32_t h) {
	zwlr_layer_surface_v1_ack_configure(s, serial);
	n.configured = true;
	draw();
}
static void destroy_surface(void);
static void nls_closed(void *d, struct zwlr_layer_surface_v1 *s) { destroy_surface(); }
static const struct zwlr_layer_surface_v1_listener nls_listener = {
	.configure = nls_configure, .closed = nls_closed,
};

static void destroy_surface(void) {
	if (!n.surf) return;
	if (b.ptr_surf == n.surf) b.ptr_surf = NULL;
	zwlr_layer_surface_v1_destroy(n.ls);
	wl_surface_destroy(n.surf);
	n.surf = NULL;
	n.ls = NULL;
	shm_bufs_free(n.bufs);
	n.bufs[0].busy = n.bufs[1].busy = false;
	n.hovered = false;
	n.w = n.h = 0; /* a new surface needs its own set_size + initial commit */
}

/* Recreate/resize the surface to the stack height (or drop it when empty). */
static void relayout(void) {
	int h = panel_current() == HISTORY ? 0 : stack_h();
	if (h == 0) { destroy_surface(); return; }
	if (!n.surf) {
		n.surf = wl_compositor_create_surface(b.comp);
		n.ls = zwlr_layer_shell_v1_get_layer_surface(b.ls, n.surf, NULL,
			ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "xde-notifications");
		zwlr_layer_surface_v1_add_listener(n.ls, &nls_listener, NULL);
		zwlr_layer_surface_v1_set_anchor(n.ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
			ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
		zwlr_layer_surface_v1_set_margin(n.ls, 0, 12, 12, 0);
		n.configured = n.frame_pending = n.dirty = false;
	}
	if (h != n.h || n.w != TW) {
		n.w = TW;
		n.h = h;
		zwlr_layer_surface_v1_set_size(n.ls, TW, h);
		n.configured = false; /* wait for the new configure */
		wl_surface_commit(n.surf);
	} else {
		draw();
	}
}

/* ---------- toasts ---------- */

static void free_toast(struct toast *t) {
	free(t->app); free(t->summary); free(t->body);
	for (int i = 0; i < t->nact; i++) { free(t->act_key[i]); free(t->act_label[i]); }
	for (int i = 0; i < t->nlines; i++) free(t->lines[i]);
	free(t);
}

static struct toast *find(uint32_t id) {
	for (struct toast *t = n.list; t; t = t->next) if (t->id == id) return t;
	return NULL;
}

static void arm_timer(void) {
	uint64_t soonest = 0;
	if (!n.hovered) { /* Win11 keeps toasts up while the pointer is on them */
		for (struct toast *t = n.list; t; t = t->next)
			if (t->expire_at && (!soonest || t->expire_at < soonest)) soonest = t->expire_at;
	}
	struct itimerspec it = {0};
	if (soonest) {
		uint64_t now = now_ms(), d = soonest > now ? soonest - now : 1;
		it.it_value.tv_sec = d / 1000;
		it.it_value.tv_nsec = (d % 1000) * 1000000;
	}
	timerfd_settime(n.tfd, 0, &it, NULL);
}

static void close_toast(uint32_t id, uint32_t reason) {
	for (struct toast **pp = &n.list; *pp; pp = &(*pp)->next) {
		if ((*pp)->id != id) continue;
		struct toast *t = *pp;
		*pp = t->next;
		if (reason != 1) panel_forget(id);
		free_toast(t);
		/* the id is invalid before the signal goes out (spec) */
		sd_bus_emit_signal(n.bus, "/org/freedesktop/Notifications",
			"org.freedesktop.Notifications", "NotificationClosed", "uu", id, reason);
		relayout();
		arm_timer();
		return;
	}
}

void notify_center(bool showing) {
	if (showing) destroy_surface();
	else relayout();
}

void notify_dismiss(uint32_t id) {
	if (find(id)) close_toast(id, 2);
	else panel_forget(id);
}

/* ---------- D-Bus methods ---------- */

static int m_caps(sd_bus_message *m, void *ud, sd_bus_error *e) {
	sd_bus_message *r;
	sd_bus_message_new_method_return(m, &r);
	sd_bus_message_append(r, "as", 2, "actions", "body");
	int ret = sd_bus_send(NULL, r, NULL);
	sd_bus_message_unref(r);
	return ret;
}

static int m_info(sd_bus_message *m, void *ud, sd_bus_error *e) {
	return sd_bus_reply_method_return(m, "ssss", "Xplora DE", "Xplora", "0.1", "1.3");
}

static int m_close(sd_bus_message *m, void *ud, sd_bus_error *e) {
	uint32_t id;
	int r = sd_bus_message_read(m, "u", &id);
	if (r < 0) return r;
	if (find(id)) close_toast(id, 3);
	return sd_bus_reply_method_return(m, "");
}

static int m_notify(sd_bus_message *m, void *ud, sd_bus_error *e) {
	const char *app, *icon, *summary, *body;
	uint32_t replaces;
	int r = sd_bus_message_read(m, "susss", &app, &replaces, &icon, &summary, &body);
	if (r < 0) return r;
	struct toast *t = calloc(1, sizeof(*t));
	t->urgency = 1;
	/* actions: [key, label, key, label, ...] */
	r = sd_bus_message_enter_container(m, 'a', "s");
	if (r < 0) { free(t); return r; }
	const char *key, *label;
	while (sd_bus_message_read(m, "s", &key) > 0) {
		if (sd_bus_message_read(m, "s", &label) <= 0) break;
		if (!strcmp(key, "default")) { t->has_default = true; continue; }
		if (t->nact < MAXACT) {
			t->act_key[t->nact] = strdup(key);
			t->act_label[t->nact] = strdup(label);
			t->nact++;
		}
	}
	sd_bus_message_exit_container(m);
	r = sd_bus_message_enter_container(m, 'a', "{sv}");
	if (r < 0) { free_toast(t); return r; }
	while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
		const char *hk;
		sd_bus_message_read(m, "s", &hk);
		if (!strcmp(hk, "urgency") && sd_bus_message_enter_container(m, 'v', "y") > 0) {
			sd_bus_message_read(m, "y", &t->urgency);
			sd_bus_message_exit_container(m);
		} else {
			sd_bus_message_skip(m, "v");
		}
		sd_bus_message_exit_container(m);
	}
	sd_bus_message_exit_container(m);
	int32_t timeout;
	r = sd_bus_message_read(m, "i", &timeout);
	if (r < 0) { free_toast(t); return r; }

	t->app = strdup(app);
	t->summary = strdup(summary);
	t->body = strdup(body);
	/* -1 = server default; critical never expires on its own (spec) */
	if (timeout < 0) t->timeout_ms = t->urgency == 2 ? 0 : DEFAULT_MS;
	else t->timeout_ms = timeout;
	t->expire_at = t->timeout_ms ? now_ms() + t->timeout_ms : 0;
	if (!n.f13) {
		n.f13 = paint_font(b.datadir, "pixelsize=13");
		n.f14b = paint_font(b.datadir, "pixelsize=14:weight=semibold");
	}
	wrap_body(t);

	struct toast *old = replaces ? find(replaces) : NULL;
	if (old) { /* replace in place, same id and position */
		t->id = old->id;
		t->next = old->next;
		for (struct toast **pp = &n.list; *pp; pp = &(*pp)->next) {
			if (*pp == old) { *pp = t; break; }
		}
		free_toast(old);
	} else {
		t->id = n.next_id++;
		if (n.next_id == 0) n.next_id = 1;
		t->next = n.list;
		n.list = t;
	}
	panel_record(t->id, app, summary, body);
	relayout();
	arm_timer();
	return sd_bus_reply_method_return(m, "u", t->id);
}

static const sd_bus_vtable vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("GetCapabilities", "", "as", m_caps, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Notify", "susssasa{sv}i", "u", m_notify, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("CloseNotification", "u", "", m_close, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("GetServerInformation", "", "ssss", m_info, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
	SD_BUS_SIGNAL("ActionInvoked", "us", 0),
	SD_BUS_VTABLE_END,
};

/* ---------- pointer ---------- */

bool notify_owns(struct wl_surface *s) { return s && s == n.surf; }

void notify_motion(double x, double y) {
	bool was = n.hovered;
	n.mx = x; n.my = y; n.hovered = true;
	if (!was) arm_timer();
	draw();
}

void notify_leave(void) {
	n.hovered = false;
	n.press_kind = HIT_NONE;
	/* give toasts that ran out while hovered a short grace period */
	uint64_t min = now_ms() + 2000;
	for (struct toast *t = n.list; t; t = t->next)
		if (t->expire_at && t->expire_at < min) t->expire_at = min;
	arm_timer();
	draw();
}

void notify_button(bool pressed) {
	struct toast *t = NULL;
	int a = -1;
	int k = hit(n.mx, n.my, &t, &a);
	if (pressed) {
		n.press_kind = k;
		n.press_idx = a;
		n.press_id = t ? t->id : 0;
		return;
	}
	if (!t || k != n.press_kind || t->id != n.press_id || a != n.press_idx) {
		n.press_kind = HIT_NONE;
		return;
	}
	n.press_kind = HIT_NONE;
	uint32_t id = t->id;
	if (k == HIT_ACTION) {
		sd_bus_emit_signal(n.bus, "/org/freedesktop/Notifications",
			"org.freedesktop.Notifications", "ActionInvoked", "us", id, t->act_key[a]);
	} else if (k == HIT_BODY && t->has_default) {
		sd_bus_emit_signal(n.bus, "/org/freedesktop/Notifications",
			"org.freedesktop.Notifications", "ActionInvoked", "us", id, "default");
	}
	close_toast(id, 2); /* dismissed by the user */
}

/* ---------- loop integration ---------- */

bool notify_init(void) {
	n.tfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	if (sd_bus_open_user(&n.bus) < 0) {
		fprintf(stderr, "xde-bar: no session bus, notifications off\n");
		n.bus = NULL;
		return false;
	}
	sd_bus_add_object_vtable(n.bus, NULL, "/org/freedesktop/Notifications",
		"org.freedesktop.Notifications", vtable, NULL);
	int r = sd_bus_request_name(n.bus, "org.freedesktop.Notifications", 0);
	if (r < 0) {
		fprintf(stderr, "xde-bar: another notification server owns the name (%s)\n",
			strerror(-r));
		/* keep the connection: the tray still uses it */
		n.noserver = true;
		return false;
	}
	return true;
}

sd_bus *notify_bus(void) { return n.bus; }

/* Fills 2 pollfds (bus, expiry timer); returns the poll timeout sd-bus wants. */
int notify_pollfds(struct pollfd *p) {
	p[0] = (struct pollfd){ .fd = -1 };
	p[1] = (struct pollfd){ .fd = n.tfd, .events = POLLIN };
	if (!n.bus) return -1;
	p[0].fd = sd_bus_get_fd(n.bus);
	p[0].events = sd_bus_get_events(n.bus);
	uint64_t usec;
	if (sd_bus_get_timeout(n.bus, &usec) < 0 || usec == UINT64_MAX) return -1;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	uint64_t now = (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
	return usec <= now ? 0 : (int)((usec - now + 999) / 1000);
}

void notify_dispatch(struct pollfd *p) {
	if (n.bus) {
		while (sd_bus_process(n.bus, NULL) > 0) {}
	}
	if (p[1].revents & POLLIN) {
		uint64_t x;
		(void)!read(n.tfd, &x, sizeof(x));
		uint64_t now = now_ms();
		bool again = true;
		while (again) { /* close_toast edits the list */
			again = false;
			for (struct toast *t = n.list; t; t = t->next) {
				if (t->expire_at && t->expire_at <= now) {
					close_toast(t->id, 1);
					again = true;
					break;
				}
			}
		}
		arm_timer();
	}
	if (n.bus) sd_bus_flush(n.bus);
}
