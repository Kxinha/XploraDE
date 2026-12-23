/* What happens when nobody touches the computer: screens off, lock, suspend
 * (xde.conf idle_screen_off, idle_lock, idle_suspend, in minutes, 0 = never).
 * Input only stores a timestamp; one timer sleeps until the next limit and
 * then looks at it, so a fast mouse costs nothing here.
 * Also ext-idle-notify (other programs' timers), idle-inhibit (video players)
 * and wlr-output-power-management (wlopm and friends). */
#include "xde.h"
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>

static int64_t mono_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- screens on and off (the layout, windows and bars stay as they are) ---- */

static bool screen_power(struct xde_output *o, bool on) {
	struct wlr_output *wo = o->wlr_output;
	if (on ? !o->dpms_off : (!wo->enabled || !wlr_output_layout_get(o->server->output_layout, wo))) return false;
	struct wlr_output_state st;
	wlr_output_state_init(&st);
	wlr_output_state_set_enabled(&st, on);
	if (on) {
		if (wo->current_mode) wlr_output_state_set_mode(&st, wo->current_mode);
		else if (wo->width > 0) wlr_output_state_set_custom_mode(&st, wo->width, wo->height, wo->refresh);
	}
	o->dpms_off = !on;
	bool ok = output_modeset(o, &st, false);
	wlr_output_state_finish(&st);
	if (!ok) {
		wlr_log(WLR_ERROR, "%s: could not turn the screen %s", wo->name, on ? "on" : "off");
		o->dpms_off = on;
		return false;
	}
	if (on) {
		o->color_dirty = true;
		wlr_output_schedule_frame(wo);
	}
	return true;
}

void screens_power(struct xde_server *server, bool on) {
	server->screens_off = !on;
	struct xde_output *o;
	wl_list_for_each(o, &server->outputs, link) screen_power(o, on);
}

static void power_set_mode(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, power_set);
	struct wlr_output_power_v1_set_mode_event *ev = data;
	struct xde_output *o = output_for(server, ev->output);
	if (o) screen_power(o, ev->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON);
}

/* ---- who keeps the screen on ---- */

static bool inhibited(struct xde_server *server) {
	/* a fullscreen window you can see: game with a controller, video */
	struct xde_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link)
		if (t->fullscreen && !t->minimized && t->ws == server->ws) return true;
	struct wlr_idle_inhibitor_v1 *in;
	wl_list_for_each(in, &server->idle_inhibit->inhibitors, link) {
		struct wlr_surface *root = wlr_surface_get_root_surface(in->surface);
		if (!root->mapped) continue;
		bool hidden = false;
		wl_list_for_each(t, &server->toplevels, link)
			if (tl_surface(t) == root) hidden = t->minimized || t->ws != server->ws;
		if (!hidden) return true;
	}
	return false;
}

void idle_inhibit_update(struct xde_server *server) {
	if (server->idle_notifier) wlr_idle_notifier_v1_set_inhibited(server->idle_notifier, inhibited(server));
}

struct inhibitor { struct xde_server *server; struct wl_listener destroy; };
static void inhibitor_gone(struct wl_listener *l, void *data) {
	struct inhibitor *in = wl_container_of(l, in, destroy);
	struct xde_server *server = in->server;
	wl_list_remove(&in->destroy.link);
	free(in);
	server->act = mono_ms(); /* the video just ended: full time from here */
	/* it is still in the list during this signal: look again right after */
	wl_event_source_timer_update(server->idle_timer, 1);
	server->idle_armed = true;
}
static void new_inhibitor(struct wl_listener *l, void *data) {
	struct xde_server *server = wl_container_of(l, server, new_inhibitor);
	struct wlr_idle_inhibitor_v1 *wi = data;
	struct inhibitor *in = calloc(1, sizeof(*in));
	if (!in) return;
	in->server = server;
	in->destroy.notify = inhibitor_gone;
	wl_signal_add(&wi->events.destroy, &in->destroy);
	idle_inhibit_update(server);
}

/* ---- the timer ---- */

static int idle_tick(void *data) {
	struct xde_server *server = data;
	int64_t now = mono_ms();
	bool keep = inhibited(server);
	wlr_idle_notifier_v1_set_inhibited(server->idle_notifier, keep);
	if (keep && !server->locked) server->act = now;
	int64_t idle = now - server->act, next = 0;
	int off = server->idle_off;
	/* on the lock screen nobody is reading: one minute is enough */
	if (server->locked && off > server->idle_unit) off = server->idle_unit;
	struct { int limit; bool done; } st[3] = {
		{ off, server->screens_off },
		{ server->idle_lock, server->locked || server->idle_locked },
		{ server->idle_suspend, server->idle_suspended },
	};
	for (int i = 0; i < 3; i++) {
		if (st[i].limit <= 0 || st[i].done) continue;
		if (idle < st[i].limit) {
			if (!next || st[i].limit - idle < next) next = st[i].limit - idle;
			continue;
		}
		if (i == 0) screens_power(server, false);
		else if (i == 1) {
			server->idle_locked = true;
			xde_lock_now(server);
			next = 1000; /* locked now: the shorter screen limit applies */
		} else {
			server->idle_suspended = true;
			const char *cmd = getenv("XDE_SUSPEND_CMD");
			xde_spawn(cmd && *cmd ? cmd : "systemctl suspend");
		}
	}
	server->idle_armed = next > 0;
	wl_event_source_timer_update(server->idle_timer, next > 0 ? (int)next : 0);
	return 0;
}

/* Someone is here. True if the screens were off: that key or click only wakes. */
bool xde_activity(struct xde_server *server) {
	bool woke = server->screens_off;
	int64_t now = mono_ms();
	server->act = now;
	if (woke) screens_power(server, true);
	server->idle_locked = server->idle_suspended = false;
	if (!server->idle_armed) idle_tick(server);
	if (now - server->act_sent >= 250) { /* enough for other programs' timers */
		server->act_sent = now;
		wlr_idle_notifier_v1_notify_activity(server->idle_notifier, server->seat);
	}
	return woke;
}

static int minutes(struct xde_server *server, const char *key, const char *def) {
	char v[16];
	themefile_conf_get(server->config_path, key, v, sizeof(v), def);
	int m = atoi(v);
	return m > 0 && m <= 1440 ? m * server->idle_unit : 0;
}
void idle_config(struct xde_server *server) {
	const char *u = getenv("XDE_IDLE_UNIT_MS"); /* tests: shorter "minutes" */
	server->idle_unit = u && atoi(u) > 0 ? atoi(u) : 60000;
	server->idle_off = minutes(server, "idle_screen_off", "10");
	server->idle_lock = server->greeter ? 0 : minutes(server, "idle_lock", "15");
	server->idle_suspend = server->greeter ? 0 : minutes(server, "idle_suspend", "0");
	if (server->idle_timer) idle_tick(server);
}

void idle_init(struct xde_server *server) {
	struct wl_display *d = server->wl_display;
	server->idle_notifier = wlr_idle_notifier_v1_create(d);
	server->idle_inhibit = wlr_idle_inhibit_v1_create(d);
	server->new_inhibitor.notify = new_inhibitor;
	wl_signal_add(&server->idle_inhibit->events.new_inhibitor, &server->new_inhibitor);
	server->power_mgr = wlr_output_power_manager_v1_create(d);
	server->power_set.notify = power_set_mode;
	wl_signal_add(&server->power_mgr->events.set_mode, &server->power_set);
	server->act = mono_ms();
	server->idle_timer = wl_event_loop_add_timer(wl_display_get_event_loop(d), idle_tick, server);
	idle_config(server);
}
void idle_finish(struct xde_server *server) {
	wl_list_remove(&server->new_inhibitor.link);
	wl_list_remove(&server->power_set.link);
	wl_event_source_remove(server->idle_timer);
	server->idle_timer = NULL;
}
