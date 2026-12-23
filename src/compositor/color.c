/* Night light and software brightness: both are the same small table in the
 * video card (gamma LUT), so they cost nothing per frame.
 * xde.conf: night_light = off | on | auto, night_temp = 2000..6500 (kelvin),
 * night_from / night_to = HH:MM for auto. Also wlr-gamma-control for programs
 * like gammastep. */
#include "xde.h"
#include <dirent.h>
#include <math.h>
#include <wlr/render/color.h>
#include <wlr/types/wlr_gamma_control_v1.h>

/* white point of a temperature as r,g,b factors, 6500 K = 1,1,1
 * (Tanner Helland's fit of the black body curve) */
void color_white(int kelvin, double out[3]) {
	double t = kelvin / 100.0;
	double g = t <= 66 ? 99.4708025861 * log(t) - 161.1195681661 : 255;
	double b = t >= 66 ? 255 : t <= 19 ? 0 : 138.5177312231 * log(t - 10) - 305.0447927307;
	double g65 = 99.4708025861 * log(65) - 161.1195681661, b65 = 138.5177312231 * log(55) - 305.0447927307;
	out[0] = 1;
	out[1] = fmin(1, fmax(0, g / g65));
	out[2] = fmin(1, fmax(0, b / b65));
}

/* true when the commit went out (this frame is used up) */
bool color_apply(struct xde_output *o) {
	struct xde_server *server = o->server;
	o->color_dirty = false;
	size_t n = wlr_output_get_gamma_size(o->wlr_output);
	if (n < 2) return false; /* nested or virtual screen */
	int temp = server->night_on ? server->night_temp : 6500;
	if (temp == o->color_temp && server->soft_bright == o->color_bright && !o->color_force) return false;
	struct wlr_color_transform *tr = NULL;
	if (temp != 6500 || server->soft_bright != 100) {
		uint16_t *lut = malloc(3 * n * sizeof(*lut));
		if (!lut) return false;
		double w[3];
		color_white(temp, w);
		for (int c = 0; c < 3; c++) for (size_t i = 0; i < n; i++)
			lut[c * n + i] = (uint16_t)(65535.0 * i / (n - 1) * w[c] * server->soft_bright / 100 + 0.5);
		tr = wlr_color_transform_init_lut_3x1d(n, lut, lut + n, lut + 2 * n);
		free(lut);
		if (!tr) return false;
	}
	struct wlr_output_state st;
	wlr_output_state_init(&st);
	wlr_output_state_set_color_transform(&st, tr);
	bool ok = wlr_output_commit_state(o->wlr_output, &st);
	wlr_output_state_finish(&st);
	wlr_color_transform_unref(tr);
	if (!ok) wlr_log(WLR_ERROR, "%s: the driver refused the colour table", o->wlr_output->name);
	o->color_temp = temp;
	o->color_bright = server->soft_bright;
	o->color_force = false;
	return ok;
}

static void all_dirty(struct xde_server *server) {
	struct xde_output *o;
	wl_list_for_each(o, &server->outputs, link) {
		o->color_dirty = true;
		if (o->wlr_output->enabled) wlr_output_schedule_frame(o->wlr_output);
	}
}

static int hhmm(const char *s, int def) {
	int h, m;
	return sscanf(s, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60 ? h * 60 + m : def;
}

/* on or off now, and when to look again */
static int night_tick(void *data) {
	struct xde_server *server = data;
	bool on = server->night_mode == 1;
	int wait = 0;
	if (server->night_mode == 2 && server->night_from != server->night_to) {
		time_t now = time(NULL);
		struct tm tm;
		localtime_r(&now, &tm);
		int m = tm.tm_hour * 60 + tm.tm_min, a = server->night_from, b = server->night_to;
		on = a < b ? m >= a && m < b : m >= a || m < b;
		int left = ((on ? b : a) - m + 1440) % 1440;
		wait = left * 60 - tm.tm_sec;
		if (wait < 1) wait = 1;
		if (wait > 600) wait = 600; /* the clock may jump (suspend, DST) */
	}
	wl_event_source_timer_update(server->night_timer, wait * 1000);
	if (on != server->night_on || server->night_temp != server->night_shown) {
		server->night_on = on;
		server->night_shown = server->night_temp;
		all_dirty(server);
	}
	return 0;
}

void color_config(struct xde_server *server) {
	char v[32];
	const char *c = server->config_path;
	themefile_conf_get(c, "night_light", v, sizeof(v), "off");
	server->night_mode = !strcmp(v, "on") ? 1 : !strcmp(v, "auto") ? 2 : 0;
	themefile_conf_get(c, "night_temp", v, sizeof(v), "4000");
	int t = atoi(v);
	server->night_temp = t >= 2000 && t <= 6500 ? t : 4000;
	themefile_conf_get(c, "night_from", v, sizeof(v), "20:00");
	server->night_from = hhmm(v, 20 * 60);
	themefile_conf_get(c, "night_to", v, sizeof(v), "07:00");
	server->night_to = hhmm(v, 7 * 60);
	if (server->night_timer) night_tick(server);
}

static bool has_backlight(void) {
	DIR *d = opendir("/sys/class/backlight");
	if (!d) return false;
	struct dirent *e;
	bool any = false;
	while ((e = readdir(d))) if (e->d_name[0] != '.') any = true;
	closedir(d);
	return any;
}

/* Brightness keys. A laptop panel has a backlight, the shell sets it through
 * logind. Desktop monitors have none: darken the picture instead. */
void color_brightness(struct xde_server *server, int d) {
	char msg[32];
	if (has_backlight()) {
		xde_bar_send(d > 0 ? "bright up\n" : "bright down\n");
		return;
	}
	int b = server->soft_bright + d * 10;
	server->soft_bright = b < 20 ? 20 : b > 100 ? 100 : b;
	all_dirty(server);
	snprintf(msg, sizeof(msg), "osd bright %d\n", server->soft_bright);
	xde_bar_send(msg);
}

void color_init(struct xde_server *server) {
	server->soft_bright = 100;
	wlr_scene_set_gamma_control_manager_v1(server->scene, wlr_gamma_control_manager_v1_create(server->wl_display));
	server->night_timer = wl_event_loop_add_timer(wl_display_get_event_loop(server->wl_display), night_tick, server);
	color_config(server);
}
void color_finish(struct xde_server *server) {
	wl_event_source_remove(server->night_timer);
	server->night_timer = NULL;
}
