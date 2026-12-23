/* xde-portal: xdg-desktop-portal backend of Xplora DE.
 * Implements org.freedesktop.impl.portal.Screenshot and .ScreenCast
 * (interfaces as shipped in xdg-desktop-portal's data/*.xml).
 * Frames come from wlr-screencopy; screencasts are PipeWire video sources.
 * Started on demand by D-Bus activation and exits after IDLE_EXIT seconds
 * with nothing to do, so an idle desktop pays nothing for it.
 * One thread: wayland, sd-bus and the PipeWire loop share one poll(). */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <linux/input-event-codes.h>
#include <systemd/sd-bus.h>
#include <wayland-client.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/param/buffers.h>
#include "wlr-screencopy-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "../common/paint.h"
#include "../common/hidpi.h"
#include "../common/themefile.h"

#ifndef XDE_DATADIR
#define XDE_DATADIR "/usr/share/xplora-de"
#endif
#define BUSNAME "org.freedesktop.impl.portal.desktop.xde"
#define OBJ "/org/freedesktop/portal/desktop"
#define IDLE_EXIT 30
#define MAXOUT 8

/* ---------- outputs ---------- */
struct out {
	struct wl_output *wl;
	struct zxdg_output_v1 *xo;
	uint32_t name;
	char oname[64];
	int x, y, w, h; /* logical */
	/* chooser overlay */
	struct wl_surface *surf;
	struct zwlr_layer_surface_v1 *ls;
	int sw, sh;
	bool hover;
	struct wl_buffer *buf;
};

/* ---------- one screencopy of one output ---------- */
struct cap {
	struct out *o;
	struct zwlr_screencopy_frame_v1 *fr;
	struct wl_buffer *buf;
	void *px;
	size_t size;
	uint32_t fmt;
	int w, h, stride;
	bool yinv, damage;
	void (*done)(struct cap *, bool ok);
	void *ud;
};

struct cast {
	char path[256];
	sd_bus_slot *slot;
	uint32_t types, cursor;
	struct out *o;
	struct pw_stream *st;
	struct spa_hook hook;
	uint32_t node;
	sd_bus_message *start; /* Start() waiting for the node id */
	struct cap cap;
	bool capturing, streaming;
	int sent;
	int fmt_w, fmt_h, fmt_stride;
	uint32_t shm_fmt;
	struct cast *next;
};

static struct {
	struct wl_display *dpy;
	struct wl_registry *reg;
	struct wl_shm *shm;
	struct wl_compositor *comp;
	struct zwlr_screencopy_manager_v1 *sc;
	struct zxdg_output_manager_v1 *xom;
	struct zwlr_layer_shell_v1 *layer;
	struct wl_seat *seat;
	struct wl_pointer *ptr;
	struct wl_keyboard *kbd;
	struct out outs[MAXOUT];
	int nout;
	sd_bus *bus;
	struct pw_loop *loop;
	struct pw_context *ctx;
	struct pw_core *core;
	struct cast *casts;
	int busy; /* pending screenshots */
	time_t idle_since;
	/* chooser / access dialog */
	struct cast *choosing;
	sd_bus_message *asking; /* AccessDialog waiting for Permitir / Negar */
	char ask_title[160], ask_body[320], ask_grant[48], ask_deny[48];
	int ask_hit; /* 0 none, 1 grant, 2 deny under the pointer */
	double px, py;
	struct out *ptr_out;
	struct xde_theme theme;
	struct fcft_font *font, *font_big;
	const char *datadir;
} P;

/* ---------- screencopy ---------- */
static void cap_free(struct cap *c) {
	if (c->fr) zwlr_screencopy_frame_v1_destroy(c->fr);
	if (c->buf) wl_buffer_destroy(c->buf);
	if (c->px) munmap(c->px, c->size);
	c->fr = NULL; c->buf = NULL; c->px = NULL;
}

static void f_buffer(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt,
		uint32_t w, uint32_t h, uint32_t stride) {
	struct cap *c = d;
	/* keep the first shm offer that we can feed PipeWire (32 bit RGB) */
	if (c->stride && c->w) return;
	if (fmt != WL_SHM_FORMAT_XRGB8888 && fmt != WL_SHM_FORMAT_ARGB8888) return;
	c->fmt = fmt; c->w = w; c->h = h; c->stride = stride;
}
static void f_flags(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t flags) {
	((struct cap *)d)->yinv = flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT;
}
static void f_ready(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t a, uint32_t b, uint32_t n) {
	struct cap *c = d;
	c->done(c, true);
}
static void f_failed(void *d, struct zwlr_screencopy_frame_v1 *f) {
	struct cap *c = d;
	c->done(c, false);
}
static void f_damage(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {}
static void f_dmabuf(void *d, struct zwlr_screencopy_frame_v1 *f, uint32_t fmt, uint32_t w, uint32_t h) {}
static void f_buffer_done(void *d, struct zwlr_screencopy_frame_v1 *f) {
	struct cap *c = d;
	if (!c->w) { c->done(c, false); return; }
	size_t size = (size_t)c->stride * c->h;
	if (!c->buf || size != c->size) {
		if (c->buf) { wl_buffer_destroy(c->buf); munmap(c->px, c->size); }
		int fd = memfd_create("xde-portal", MFD_CLOEXEC);
		if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); c->buf = NULL; c->px = NULL; c->done(c, false); return; }
		c->px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		struct wl_shm_pool *pool = wl_shm_create_pool(P.shm, fd, size);
		c->buf = wl_shm_pool_create_buffer(pool, 0, c->w, c->h, c->stride, c->fmt);
		wl_shm_pool_destroy(pool);
		close(fd);
		c->size = size;
	}
	if (c->damage) zwlr_screencopy_frame_v1_copy_with_damage(f, c->buf);
	else zwlr_screencopy_frame_v1_copy(f, c->buf);
}
static const struct zwlr_screencopy_frame_v1_listener frame_l = {
	.buffer = f_buffer, .flags = f_flags, .ready = f_ready, .failed = f_failed,
	.damage = f_damage, .linux_dmabuf = f_dmabuf, .buffer_done = f_buffer_done,
};

/* damage = wait until the screen changes (screencasts: zero work on a still screen) */
static void cap_start(struct cap *c, struct out *o, bool cursor, bool damage) {
	if (c->fr) zwlr_screencopy_frame_v1_destroy(c->fr);
	c->o = o;
	c->w = c->stride = 0;
	c->damage = damage;
	c->fr = zwlr_screencopy_manager_v1_capture_output(P.sc, cursor, o->wl);
	zwlr_screencopy_frame_v1_add_listener(c->fr, &frame_l, c);
}

/* ---------- small sd-bus helpers ---------- */
static int reply_empty(sd_bus_message *m, uint32_t response) {
	return sd_bus_reply_method_return(m, "ua{sv}", response, 0);
}

/* ---------- Screenshot ---------- */
struct shot {
	sd_bus_message *m;
	struct cap caps[MAXOUT];
	int n, left;
	bool failed;
};

static void pictures_dir(char *out, size_t len) {
	const char *home = getenv("HOME");
	char cfg[512], line[512];
	const char *xc = getenv("XDG_CONFIG_HOME");
	snprintf(cfg, sizeof(cfg), "%s/user-dirs.dirs", xc && *xc ? xc : "");
	if (!(xc && *xc)) snprintf(cfg, sizeof(cfg), "%s/.config/user-dirs.dirs", home);
	snprintf(out, len, "%s/Pictures", home);
	FILE *f = fopen(cfg, "r");
	if (f) {
		while (fgets(line, sizeof(line), f)) {
			char *v;
			if (strncmp(line, "XDG_PICTURES_DIR=\"", 18)) continue;
			v = line + 18;
			char *e = strchr(v, '"');
			if (e) *e = 0;
			if (!strncmp(v, "$HOME", 5)) snprintf(out, len, "%s%s", home, v + 5);
			else snprintf(out, len, "%s", v);
		}
		fclose(f);
	}
	mkdir(out, 0755);
	strncat(out, "/Screenshots", len - strlen(out) - 1);
	mkdir(out, 0755);
}

/* composes every output at its layout position and writes an RGB png */
static bool write_png(struct shot *s, char *path, size_t len) {
	int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
	for (int i = 0; i < s->n; i++) {
		struct out *o = s->caps[i].o;
		if (o->x < x0) x0 = o->x;
		if (o->y < y0) y0 = o->y;
		if (o->x + s->caps[i].w > x1) x1 = o->x + s->caps[i].w;
		if (o->y + s->caps[i].h > y1) y1 = o->y + s->caps[i].h;
	}
	int W = x1 - x0, H = y1 - y0;
	if (W <= 0 || H <= 0) return false;
	uint8_t *rgb = calloc((size_t)W * H, 3);
	if (!rgb) return false;
	for (int i = 0; i < s->n; i++) {
		struct cap *c = &s->caps[i];
		for (int y = 0; y < c->h; y++) {
			int sy = c->yinv ? c->h - 1 - y : y;
			uint32_t *src = (uint32_t *)((uint8_t *)c->px + (size_t)sy * c->stride);
			uint8_t *dst = rgb + ((size_t)(c->o->y - y0 + y) * W + (c->o->x - x0)) * 3;
			for (int x = 0; x < c->w; x++) {
				dst[x * 3] = src[x] >> 16;
				dst[x * 3 + 1] = src[x] >> 8;
				dst[x * 3 + 2] = src[x];
			}
		}
	}
	char dir[400];
	pictures_dir(dir, sizeof(dir));
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	char stamp[64];
	strftime(stamp, sizeof(stamp), "%Y-%m-%d %H-%M-%S", &tm);
	snprintf(path, len, "%s/Screenshot %s.png", dir, stamp);
	for (int k = 2; access(path, F_OK) == 0 && k < 100; k++)
		snprintf(path, len, "%s/Screenshot %s (%d).png", dir, stamp, k);
	FILE *f = fopen(path, "wb");
	bool ok = false;
	if (f) {
		png_structp p = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
		png_infop info = p ? png_create_info_struct(p) : NULL;
		if (info && !setjmp(png_jmpbuf(p))) {
			png_init_io(p, f);
			png_set_IHDR(p, info, W, H, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
				PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
			png_set_compression_level(p, 3);
			png_write_info(p, info);
			for (int y = 0; y < H; y++) png_write_row(p, rgb + (size_t)y * W * 3);
			png_write_end(p, NULL);
			ok = true;
		}
		png_destroy_write_struct(&p, &info);
		fclose(f);
	}
	free(rgb);
	return ok;
}

static void shot_finish(struct shot *s) {
	char path[600];
	if (!s->failed && write_png(s, path, sizeof(path))) {
		/* file URI: percent-encode what is not a safe path char */
		char uri[2048] = "file://";
		size_t k = strlen(uri);
		for (const unsigned char *p = (const unsigned char *)path; *p && k + 4 < sizeof(uri); p++) {
			if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
					strchr("/-_.~", *p)) uri[k++] = *p;
			else k += sprintf(uri + k, "%%%02X", *p);
		}
		uri[k] = 0;
		sd_bus_reply_method_return(s->m, "ua{sv}", 0, 1, "uri", "s", uri);
		fprintf(stderr, "xde-portal: screenshot %s\n", path);
	} else {
		reply_empty(s->m, 2);
	}
	sd_bus_message_unref(s->m);
	for (int i = 0; i < s->n; i++) cap_free(&s->caps[i]);
	free(s);
	P.busy--;
	P.idle_since = time(NULL);
}

static void shot_cap_done(struct cap *c, bool ok) {
	struct shot *s = c->ud;
	if (!ok) s->failed = true;
	if (c->fr) { zwlr_screencopy_frame_v1_destroy(c->fr); c->fr = NULL; }
	if (--s->left == 0) shot_finish(s);
}

static int m_screenshot(sd_bus_message *m, void *ud, sd_bus_error *e) {
	if (!P.nout || !P.sc) return reply_empty(m, 2);
	struct shot *s = calloc(1, sizeof(*s));
	s->m = sd_bus_message_ref(m);
	s->n = s->left = P.nout;
	P.busy++;
	for (int i = 0; i < P.nout; i++) {
		s->caps[i].done = shot_cap_done;
		s->caps[i].ud = s;
		cap_start(&s->caps[i], &P.outs[i], false, false);
	}
	return 1;
}

static int m_pickcolor(sd_bus_message *m, void *ud, sd_bus_error *e) {
	return reply_empty(m, 2); /* not offered by this backend */
}

static void chooser_show(void);
static void chooser_hide(void);

static int m_access(sd_bus_message *m, void *ud, sd_bus_error *e) {
	const char *handle, *app, *parent, *title, *sub, *body;
	sd_bus_message_read(m, "osssss", &handle, &app, &parent, &title, &sub, &body);
	if (P.asking || P.choosing || !P.nout) return reply_empty(m, 2);
	snprintf(P.ask_title, sizeof(P.ask_title), "%s", title);
	snprintf(P.ask_body, sizeof(P.ask_body), "%s", *sub ? sub : body);
	snprintf(P.ask_grant, sizeof(P.ask_grant), "Allow");
	snprintf(P.ask_deny, sizeof(P.ask_deny), "Deny");
	if (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
		while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
			const char *k, *v;
			sd_bus_message_read(m, "s", &k);
			char *dst = !strcmp(k, "grant_label") ? P.ask_grant : !strcmp(k, "deny_label") ? P.ask_deny : NULL;
			if (dst && sd_bus_message_read(m, "v", "s", &v) > 0) snprintf(dst, 48, "%s", v);
			else if (!dst) sd_bus_message_skip(m, "v");
			sd_bus_message_exit_container(m);
		}
	}
	P.asking = sd_bus_message_ref(m);
	P.busy++;
	fprintf(stderr, "xde-portal: asking '%s' for '%s'\n", P.ask_title, app);
	chooser_show();
	return 1;
}

static void ask_answer(bool grant) {
	sd_bus_message *m = P.asking;
	P.asking = NULL;
	chooser_hide();
	reply_empty(m, grant ? 0 : 1);
	sd_bus_message_unref(m);
	P.busy--;
	P.idle_since = time(NULL);
	fprintf(stderr, "xde-portal: access %s\n", grant ? "granted" : "denied");
}

static const sd_bus_vtable access_vt[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("AccessDialog", "osssssa{sv}", "ua{sv}", m_access, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_VTABLE_END
};

static const sd_bus_vtable shot_vt[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Screenshot", "ossa{sv}", "ua{sv}", m_screenshot, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("PickColor", "ossa{sv}", "ua{sv}", m_pickcolor, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_PROPERTY("version", "u", NULL, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_VTABLE_END
};

/* ---------- ScreenCast ---------- */
static void cast_capture(struct cast *c);

static void cast_free(struct cast *c, bool signal) {
	if (c->start) { reply_empty(c->start, 2); sd_bus_message_unref(c->start); }
	if (c->st) pw_stream_destroy(c->st);
	cap_free(&c->cap);
	if (signal) sd_bus_emit_signal(P.bus, c->path, "org.freedesktop.impl.portal.Session", "Closed", "");
	sd_bus_slot_unref(c->slot);
	for (struct cast **pp = &P.casts; *pp; pp = &(*pp)->next)
		if (*pp == c) { *pp = c->next; break; }
	if (P.choosing == c) P.choosing = NULL;
	fprintf(stderr, "xde-portal: session %s closed\n", c->path);
	free(c);
	P.idle_since = time(NULL);
}

static void cast_cap_done(struct cap *k, bool ok) {
	struct cast *c = k->ud;
	c->capturing = false;
	if (!ok || !c->st) { if (c->streaming) cast_capture(c); return; }
	struct pw_buffer *b = pw_stream_dequeue_buffer(c->st);
	if (b) {
		struct spa_data *d = &b->buffer->datas[0];
		if (d->data && (int)d->maxsize >= k->stride * k->h) {
			for (int y = 0; y < k->h; y++) {
				int sy = k->yinv ? k->h - 1 - y : y;
				memcpy((uint8_t *)d->data + (size_t)y * k->stride,
					(uint8_t *)k->px + (size_t)sy * k->stride, k->stride);
			}
			d->chunk->offset = 0;
			d->chunk->size = k->stride * k->h;
			d->chunk->stride = k->stride;
		}
		pw_stream_queue_buffer(c->st, b);
		c->sent++;
		pw_stream_trigger_process(c->st);
	}
	if (c->streaming) cast_capture(c);
}

static void cast_capture(struct cast *c) {
	if (c->capturing || !c->o) return;
	c->capturing = true;
	c->cap.done = cast_cap_done;
	c->cap.ud = c;
	cap_start(&c->cap, c->o, c->cursor & 2, c->sent > 0);
}

static void st_state(void *d, enum pw_stream_state old, enum pw_stream_state state, const char *err) {
	struct cast *c = d;
	if (c->start && state >= PW_STREAM_STATE_PAUSED) {
		c->node = pw_stream_get_node_id(c->st);
		if (c->node != SPA_ID_INVALID) {
			sd_bus_message *r = NULL;
			sd_bus_message_new_method_return(c->start, &r);
			sd_bus_message_append(r, "u", 0);
			sd_bus_message_open_container(r, 'a', "{sv}");
			sd_bus_message_open_container(r, 'e', "sv");
			sd_bus_message_append(r, "s", "streams");
			sd_bus_message_open_container(r, 'v', "a(ua{sv})");
			sd_bus_message_open_container(r, 'a', "(ua{sv})");
			sd_bus_message_open_container(r, 'r', "ua{sv}");
			sd_bus_message_append(r, "u", c->node);
			sd_bus_message_append(r, "a{sv}", 3,
				"position", "(ii)", c->o->x, c->o->y,
				"size", "(ii)", c->o->w, c->o->h,
				"source_type", "u", 1);
			sd_bus_message_close_container(r);
			sd_bus_message_close_container(r);
			sd_bus_message_close_container(r);
			sd_bus_message_close_container(r);
			sd_bus_message_close_container(r);
			sd_bus_send(P.bus, r, NULL);
			sd_bus_message_unref(r);
			sd_bus_message_unref(c->start);
			c->start = NULL;
			fprintf(stderr, "xde-portal: %s streams %s as node %u\n", c->path, c->o->oname, c->node);
		}
	}
	bool was = c->streaming;
	c->streaming = state == PW_STREAM_STATE_STREAMING;
	/* the first frame goes out right away, later ones only when the screen changes */
	if (c->streaming && !was) { c->sent = 0; cast_capture(c); }
	fprintf(stderr, "xde-portal: stream %s\n", pw_stream_state_as_string(state));
	if (state == PW_STREAM_STATE_ERROR) fprintf(stderr, "xde-portal: stream error %s\n", err ? err : "");
}

static void st_param(void *d, uint32_t id, const struct spa_pod *param) {
	struct cast *c = d;
	if (id != SPA_PARAM_Format || !param) return;
	uint8_t buf[512];
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
	const struct spa_pod *p[1];
	p[0] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
		SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
		SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1),
		SPA_PARAM_BUFFERS_size, SPA_POD_Int(c->fmt_stride * c->fmt_h),
		SPA_PARAM_BUFFERS_stride, SPA_POD_Int(c->fmt_stride),
		SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr)));
	pw_stream_update_params(c->st, p, 1);
}

static const struct pw_stream_events st_events = {
	PW_VERSION_STREAM_EVENTS,
	.state_changed = st_state,
	.param_changed = st_param,
};

static void probe_done(struct cap *k, bool ok);

/* format needs the real buffer size: one probe screencopy first */
static void cast_begin(struct cast *c, struct out *o) {
	c->o = o;
	c->cap.done = probe_done;
	c->cap.ud = c;
	cap_start(&c->cap, o, false, false);
}

static void probe_done(struct cap *k, bool ok) {
	struct cast *c = k->ud;
	if (!ok) { reply_empty(c->start, 2); sd_bus_message_unref(c->start); c->start = NULL; return; }
	zwlr_screencopy_frame_v1_destroy(k->fr);
	k->fr = NULL;
	c->fmt_w = k->w; c->fmt_h = k->h; c->fmt_stride = k->stride; c->shm_fmt = k->fmt;
	if (!P.core) {
		P.core = pw_context_connect(P.ctx, NULL, 0);
		if (!P.core) { reply_empty(c->start, 2); sd_bus_message_unref(c->start); c->start = NULL; return; }
	}
	c->st = pw_stream_new(P.core, "xde-screencast", pw_properties_new(
		PW_KEY_MEDIA_CLASS, "Video/Source", PW_KEY_MEDIA_TYPE, "Video",
		PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Screen", NULL));
	pw_stream_add_listener(c->st, &c->hook, &st_events, c);
	uint8_t buf[512];
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
	const struct spa_pod *p[1];
	p[0] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
		SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
		SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
		SPA_FORMAT_VIDEO_format, SPA_POD_Id(c->shm_fmt == WL_SHM_FORMAT_ARGB8888 ?
			SPA_VIDEO_FORMAT_BGRA : SPA_VIDEO_FORMAT_BGRx),
		SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&SPA_RECTANGLE(c->fmt_w, c->fmt_h)),
		SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&SPA_FRACTION(0, 1)),
		SPA_FORMAT_VIDEO_maxFramerate, SPA_POD_CHOICE_RANGE_Fraction(
			&SPA_FRACTION(60, 1), &SPA_FRACTION(1, 1), &SPA_FRACTION(60, 1)));
	pw_stream_connect(c->st, PW_DIRECTION_OUTPUT, PW_ID_ANY,
		PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS, p, 1);
}

static struct cast *cast_at(const char *path) {
	for (struct cast *c = P.casts; c; c = c->next) if (!strcmp(c->path, path)) return c;
	return NULL;
}

static int m_close(sd_bus_message *m, void *ud, sd_bus_error *e) {
	struct cast *c = cast_at(sd_bus_message_get_path(m));
	if (c) cast_free(c, false);
	return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable session_vt[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("Close", "", "", m_close, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_SIGNAL("Closed", "", 0),
	SD_BUS_PROPERTY("version", "u", NULL, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_VTABLE_END
};

static int m_create(sd_bus_message *m, void *ud, sd_bus_error *e) {
	const char *handle, *session, *app;
	if (sd_bus_message_read(m, "oos", &handle, &session, &app) < 0) return reply_empty(m, 2);
	struct cast *c = calloc(1, sizeof(*c));
	snprintf(c->path, sizeof(c->path), "%s", session);
	c->types = 1;
	c->cursor = 2;
	static uint32_t one = 1;
	sd_bus_add_object_vtable(P.bus, &c->slot, c->path, "org.freedesktop.impl.portal.Session", session_vt, &one);
	c->next = P.casts;
	P.casts = c;
	fprintf(stderr, "xde-portal: session %s for '%s'\n", c->path, app);
	return sd_bus_reply_method_return(m, "ua{sv}", 0, 1, "session_id", "s", c->path);
}

/* reads a{sv} options, picking types and cursor_mode */
static void read_opts(sd_bus_message *m, struct cast *c) {
	if (sd_bus_message_enter_container(m, 'a', "{sv}") <= 0) return;
	while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
		const char *k;
		sd_bus_message_read(m, "s", &k);
		uint32_t *dst = !strcmp(k, "types") ? &c->types : !strcmp(k, "cursor_mode") ? &c->cursor : NULL;
		if (dst) sd_bus_message_read(m, "v", "u", dst);
		else sd_bus_message_skip(m, "v");
		sd_bus_message_exit_container(m);
	}
	sd_bus_message_exit_container(m);
}

static int m_select(sd_bus_message *m, void *ud, sd_bus_error *e) {
	const char *handle, *session, *app;
	sd_bus_message_read(m, "oos", &handle, &session, &app);
	struct cast *c = cast_at(session);
	if (!c) return reply_empty(m, 2);
	read_opts(m, c);
	if (!(c->types & 1)) return reply_empty(m, 2); /* only monitors so far */
	return reply_empty(m, 0);
}

static int m_start(sd_bus_message *m, void *ud, sd_bus_error *e) {
	const char *handle, *session, *app, *parent;
	sd_bus_message_read(m, "ooss", &handle, &session, &app, &parent);
	struct cast *c = cast_at(session);
	if (!c || !P.nout || P.choosing || P.asking) return reply_empty(m, 2);
	c->start = sd_bus_message_ref(m);
	/* one monitor: nothing to ask. More: Win11 style "pick a screen" overlay */
	if (P.nout == 1) cast_begin(c, &P.outs[0]);
	else { P.choosing = c; chooser_show(); }
	return 1;
}

static const sd_bus_vtable cast_vt[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_METHOD("CreateSession", "oosa{sv}", "ua{sv}", m_create, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("SelectSources", "oosa{sv}", "ua{sv}", m_select, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_METHOD("Start", "oossa{sv}", "ua{sv}", m_start, SD_BUS_VTABLE_UNPRIVILEGED),
	SD_BUS_PROPERTY("AvailableSourceTypes", "u", NULL, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("AvailableCursorModes", "u", NULL, 4, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("version", "u", NULL, 8, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_VTABLE_END
};
/* userdata for cast_vt: { AvailableSourceTypes, AvailableCursorModes, version } */
static uint32_t cast_props[3] = { 1, 1 | 2, 4 };
static uint32_t shot_version = 2;

/* ---------- chooser overlay ---------- */
static void draw_chooser(struct out *o) {
	if (!o->ls || !o->sw) return;
	int w = o->sw, h = o->sh;
	struct canvas cv = hidpi_canvas(o->surf, w, h);
	size_t size = (size_t)cv.pw * cv.ph * 4;
	int fd = memfd_create("xde-portal-ui", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size) < 0) { if (fd >= 0) close(fd); return; }
	uint32_t *px = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	cv.px = px;
	struct xde_theme *t = &P.theme;
	if (P.asking) {
		paint_fill(&cv, 0, 0, w, h, 0x80000000);
		if (o == &P.outs[0]) {
			int cw = 440, ch = 172, cx = (w - cw) / 2, cy = (h - ch) / 2;
			paint_rrect(&cv, cx - 1, cy - 1, cw + 2, ch + 2, 9, premul(t->menu_border, 1));
			paint_rrect(&cv, cx, cy, cw, ch, 8, premul(t->menu_bg, 1));
			paint_text(&cv, P.font_big, P.ask_title, cx + 24, cy + 40, cx + cw - 24, premul(t->bar_fg, 1));
			paint_text(&cv, P.font, P.ask_body, cx + 24, cy + 72, cx + cw - 24, premul(t->bar_fg2, 1));
			/* footer like a Win11 dialog: primary on the left */
			paint_fill(&cv, cx + 1, cy + ch - 72, cw - 2, 1, premul(t->menu_border, 1));
			int bw = (cw - 24 * 2 - 8) / 2, by = cy + ch - 52;
			paint_rrect(&cv, cx + 24, by, bw, 32, 4, premul(t->accent, P.ask_hit == 1 ? 0.88f : 1));
			paint_rrect(&cv, cx + 24 + bw + 8 - 1, by - 1, bw + 2, 34, 5, premul(t->menu_field_border, 1));
			paint_rrect(&cv, cx + 24 + bw + 8, by, bw, 32, 4, premul(P.ask_hit == 2 ? t->bar_hover : t->menu_field, 1));
			int lw = paint_text_width(P.font, P.ask_grant);
			paint_text(&cv, P.font, P.ask_grant, cx + 24 + (bw - lw) / 2, by + 20, cx + cw, 0xffffffff);
			lw = paint_text_width(P.font, P.ask_deny);
			paint_text(&cv, P.font, P.ask_deny, cx + 24 + bw + 8 + (bw - lw) / 2, by + 20, cx + cw, premul(t->bar_fg, 1));
		}
		goto commit;
	}
	/* dim the screen, accent frame when hovered, card in the middle */
	paint_fill(&cv, 0, 0, w, h, o->hover ? 0x40000000 : 0x80000000);
	if (o->hover)
		for (int k = 0; k < 4; k++) {
			paint_fill(&cv, k, 0, 1, h, premul(t->accent, 1));
			paint_fill(&cv, w - 1 - k, 0, 1, h, premul(t->accent, 1));
			paint_fill(&cv, 0, k, w, 1, premul(t->accent, 1));
			paint_fill(&cv, 0, h - 1 - k, w, 1, premul(t->accent, 1));
		}
	int cw = 360, ch = 112, cx = (w - cw) / 2, cy = (h - ch) / 2;
	paint_rrect(&cv, cx - 1, cy - 1, cw + 2, ch + 2, 9, premul(t->menu_border, 1));
	paint_rrect(&cv, cx, cy, cw, ch, 8, premul(t->menu_bg, 1));
	const char *l1 = "Share this screen";
	char l2[96];
	snprintf(l2, sizeof(l2), "%s  ·  %dx%d", o->oname, o->w, o->h);
	const char *l3 = "Click to choose, Esc cancels";
	paint_text(&cv, P.font_big, l1, cx + (cw - paint_text_width(P.font_big, l1)) / 2, cy + 38, cx + cw, premul(t->bar_fg, 1));
	paint_text(&cv, P.font, l2, cx + (cw - paint_text_width(P.font, l2)) / 2, cy + 64, cx + cw, premul(t->bar_fg2, 1));
	paint_text(&cv, P.font, l3, cx + (cw - paint_text_width(P.font, l3)) / 2, cy + 90, cx + cw, premul(t->accent, 1));
commit:;
	struct wl_shm_pool *pool = wl_shm_create_pool(P.shm, fd, size);
	struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, cv.pw, cv.ph, cv.pw * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	munmap(px, size);
	hidpi_attach(o->surf, b, w, h);
	wl_surface_commit(o->surf);
	if (o->buf) wl_buffer_destroy(o->buf);
	o->buf = b;
}

static void rescale(void *d) { for (int i = 0; i < P.nout; i++) if (P.outs[i].surf) draw_chooser(&P.outs[i]); }

static void ls_configure(void *d, struct zwlr_layer_surface_v1 *s, uint32_t serial, uint32_t w, uint32_t h) {
	struct out *o = d;
	zwlr_layer_surface_v1_ack_configure(s, serial);
	o->sw = w; o->sh = h;
	draw_chooser(o);
}
static void ls_closed(void *d, struct zwlr_layer_surface_v1 *s) {
	if (P.asking) { ask_answer(false); return; }
	struct cast *c = P.choosing;
	chooser_hide();
	if (c && c->start) { reply_empty(c->start, 1); sd_bus_message_unref(c->start); c->start = NULL; }
}
static const struct zwlr_layer_surface_v1_listener ls_l = { .configure = ls_configure, .closed = ls_closed };

static void chooser_show(void) {
	if (!P.layer && P.asking) { ask_answer(false); return; }
	if (!P.layer) { /* no layer shell: share the first screen */
		struct cast *c = P.choosing; P.choosing = NULL; cast_begin(c, &P.outs[0]); return;
	}
	for (int i = 0; i < P.nout; i++) {
		struct out *o = &P.outs[i];
		o->surf = wl_compositor_create_surface(P.comp);
		hidpi_add(o->surf, rescale, NULL);
		o->ls = zwlr_layer_shell_v1_get_layer_surface(P.layer, o->surf, o->wl,
			ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "xde-screenpick");
		zwlr_layer_surface_v1_set_anchor(o->ls, 15);
		zwlr_layer_surface_v1_set_exclusive_zone(o->ls, -1);
		zwlr_layer_surface_v1_set_keyboard_interactivity(o->ls,
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
		zwlr_layer_surface_v1_add_listener(o->ls, &ls_l, o);
		wl_surface_commit(o->surf);
	}
}

static void chooser_hide(void) {
	for (int i = 0; i < P.nout; i++) {
		struct out *o = &P.outs[i];
		if (o->ls) zwlr_layer_surface_v1_destroy(o->ls);
		if (o->surf) { hidpi_del(o->surf); wl_surface_destroy(o->surf); }
		if (o->buf) wl_buffer_destroy(o->buf);
		o->buf = NULL;
		o->ls = NULL; o->surf = NULL; o->sw = 0; o->hover = false;
	}
	P.choosing = NULL;
	P.ptr_out = NULL;
}

static int ask_hit_at(struct out *o, double x, double y) {
	if (!P.asking || o != &P.outs[0]) return 0;
	int cw = 440, ch = 172, cx = (o->sw - cw) / 2, cy = (o->sh - ch) / 2;
	int bw = (cw - 24 * 2 - 8) / 2, by = cy + ch - 52;
	if (y < by || y >= by + 32) return 0;
	if (x >= cx + 24 && x < cx + 24 + bw) return 1;
	if (x >= cx + 24 + bw + 8 && x < cx + 24 + 2 * bw + 8) return 2;
	return 0;
}

static struct out *out_of_surface(struct wl_surface *s) {
	for (int i = 0; i < P.nout; i++) if (P.outs[i].surf == s && s) return &P.outs[i];
	return NULL;
}

static void p_enter(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
	struct out *o = out_of_surface(s);
	if (P.ptr_out && P.ptr_out != o) { P.ptr_out->hover = false; draw_chooser(P.ptr_out); }
	P.ptr_out = o;
	P.px = wl_fixed_to_double(x); P.py = wl_fixed_to_double(y);
	if (o) { o->hover = true; P.ask_hit = ask_hit_at(o, P.px, P.py); draw_chooser(o); }
}
static void p_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
	struct out *o = out_of_surface(s);
	if (o) { o->hover = false; draw_chooser(o); }
	if (P.ptr_out == o) P.ptr_out = NULL;
}
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
	P.px = wl_fixed_to_double(x); P.py = wl_fixed_to_double(y);
	if (!P.asking || !P.ptr_out) return;
	int h = ask_hit_at(P.ptr_out, P.px, P.py);
	if (h != P.ask_hit) { P.ask_hit = h; draw_chooser(P.ptr_out); }
}
static void p_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t t, uint32_t button, uint32_t state) {
	if (state != WL_POINTER_BUTTON_STATE_PRESSED || !P.ptr_out) return;
	if (P.asking) {
		int h = button == BTN_LEFT ? ask_hit_at(P.ptr_out, P.px, P.py) : 0;
		if (h) ask_answer(h == 1);
		return;
	}
	if (!P.choosing) return;
	struct cast *c = P.choosing;
	struct out *o = P.ptr_out;
	chooser_hide();
	if (button == BTN_LEFT) cast_begin(c, o);
	else { reply_empty(c->start, 1); sd_bus_message_unref(c->start); c->start = NULL; }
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

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t f, int fd, uint32_t s) { close(fd); }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su, struct wl_array *a) {}
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *su) {}
static void k_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t t, uint32_t key, uint32_t state) {
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
	if (P.asking) {
		if (key == KEY_ESC) ask_answer(false);
		else if (key == KEY_ENTER) ask_answer(true);
		return;
	}
	if (!P.choosing) return;
	struct cast *c = P.choosing;
	if (key == KEY_ESC) {
		chooser_hide();
		reply_empty(c->start, 1);
		sd_bus_message_unref(c->start);
		c->start = NULL;
	} else if (key == KEY_ENTER && (P.ptr_out || P.nout)) {
		struct out *o = P.ptr_out ? P.ptr_out : &P.outs[0];
		chooser_hide();
		cast_begin(c, o);
	}
}
static void k_mods(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) {}
static void k_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t de) {}
static const struct wl_keyboard_listener kbd_l = {
	.keymap = k_keymap, .enter = k_enter, .leave = k_leave, .key = k_key, .modifiers = k_mods, .repeat_info = k_repeat,
};

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps) {
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !P.ptr) {
		P.ptr = wl_seat_get_pointer(s);
		wl_pointer_add_listener(P.ptr, &ptr_l, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !P.kbd) {
		P.kbd = wl_seat_get_keyboard(s);
		wl_keyboard_add_listener(P.kbd, &kbd_l, NULL);
	}
}
static void seat_name(void *d, struct wl_seat *s, const char *n) {}
static const struct wl_seat_listener seat_l = { .capabilities = seat_caps, .name = seat_name };

/* ---------- registry ---------- */
static void xo_pos(void *d, struct zxdg_output_v1 *x, int32_t px, int32_t py) { struct out *o = d; o->x = px; o->y = py; }
static void xo_size(void *d, struct zxdg_output_v1 *x, int32_t w, int32_t h) { struct out *o = d; o->w = w; o->h = h; }
static void xo_done(void *d, struct zxdg_output_v1 *x) {}
static void xo_name(void *d, struct zxdg_output_v1 *x, const char *n) { struct out *o = d; snprintf(o->oname, sizeof(o->oname), "%s", n); }
static void xo_desc(void *d, struct zxdg_output_v1 *x, const char *n) {}
static const struct zxdg_output_v1_listener xo_l = {
	.logical_position = xo_pos, .logical_size = xo_size, .done = xo_done, .name = xo_name, .description = xo_desc,
};

static void out_xdg(struct out *o) {
	if (!P.xom || o->xo) return;
	o->xo = zxdg_output_manager_v1_get_xdg_output(P.xom, o->wl);
	zxdg_output_v1_add_listener(o->xo, &xo_l, o);
}

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
	if (!strcmp(iface, wl_shm_interface.name)) P.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (hidpi_global(r, name, iface)) return;
	else if (!strcmp(iface, wl_compositor_interface.name)) P.comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (!strcmp(iface, zwlr_screencopy_manager_v1_interface.name))
		P.sc = wl_registry_bind(r, name, &zwlr_screencopy_manager_v1_interface, ver < 3 ? ver : 3);
	else if (!strcmp(iface, zxdg_output_manager_v1_interface.name)) {
		P.xom = wl_registry_bind(r, name, &zxdg_output_manager_v1_interface, ver < 3 ? ver : 3);
		for (int i = 0; i < P.nout; i++) out_xdg(&P.outs[i]);
	} else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
		P.layer = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !P.seat) {
		P.seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
		wl_seat_add_listener(P.seat, &seat_l, NULL);
	} else if (!strcmp(iface, wl_output_interface.name) && P.nout < MAXOUT) {
		struct out *o = &P.outs[P.nout++];
		memset(o, 0, sizeof(*o));
		o->name = name;
		o->wl = wl_registry_bind(r, name, &wl_output_interface, 1);
		out_xdg(o);
	}
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t name) {
	for (int i = 0; i < P.nout; i++) {
		if (P.outs[i].name != name) continue;
		struct out *gone = &P.outs[i];
		if (P.choosing) chooser_hide();
		/* a cast of an unplugged screen ends */
		for (struct cast *c = P.casts, *n; c; c = n) { n = c->next; if (c->o == gone) cast_free(c, true); }
		if (gone->xo) zxdg_output_v1_destroy(gone->xo);
		wl_output_destroy(gone->wl);
		/* keep the cast pointers valid: move the last one into the hole and fix them */
		struct out *last = &P.outs[P.nout - 1];
		if (gone != last) {
			*gone = *last;
			if (gone->xo) zxdg_output_v1_set_user_data(gone->xo, gone);
			for (struct cast *c = P.casts; c; c = c->next) if (c->o == last) c->o = gone;
		}
		P.nout--;
		return;
	}
}
static const struct wl_registry_listener reg_l = { .global = reg_global, .global_remove = reg_remove };

int main(void) {
	P.dpy = wl_display_connect(NULL);
	if (!P.dpy) { fprintf(stderr, "xde-portal: no wayland display\n"); return 1; }
	P.reg = wl_display_get_registry(P.dpy);
	wl_registry_add_listener(P.reg, &reg_l, NULL);
	wl_display_roundtrip(P.dpy);
	wl_display_roundtrip(P.dpy);
	if (!P.sc || !P.shm) { fprintf(stderr, "xde-portal: compositor has no screencopy\n"); return 1; }

	P.datadir = getenv("XDE_DATA_DIR");
	if (!P.datadir) P.datadir = XDE_DATADIR;
	char confdir[512], conf[600];
	themefile_paths(confdir, sizeof(confdir), conf, sizeof(conf));
	themefile_load(&P.theme, conf, P.datadir);
	fcft_init(FCFT_LOG_COLORIZE_NEVER, false, FCFT_LOG_CLASS_ERROR);
	P.font = paint_font(P.datadir, "pixelsize=12");
	P.font_big = paint_font(P.datadir, "pixelsize=15:weight=semibold");

	pw_init(NULL, NULL);
	P.loop = pw_loop_new(NULL);
	P.ctx = pw_context_new(P.loop, NULL, 0);

	if (sd_bus_open_user(&P.bus) < 0) { fprintf(stderr, "xde-portal: no session bus\n"); return 1; }
	sd_bus_add_object_vtable(P.bus, NULL, OBJ, "org.freedesktop.impl.portal.Screenshot", shot_vt, &shot_version);
	sd_bus_add_object_vtable(P.bus, NULL, OBJ, "org.freedesktop.impl.portal.ScreenCast", cast_vt, cast_props);
	sd_bus_add_object_vtable(P.bus, NULL, OBJ, "org.freedesktop.impl.portal.Access", access_vt, NULL);
	if (sd_bus_request_name(P.bus, BUSNAME, 0) < 0) { fprintf(stderr, "xde-portal: name taken\n"); return 1; }
	fprintf(stderr, "xde-portal: ready, %d output(s)\n", P.nout);

	P.idle_since = time(NULL);
	struct pollfd fds[3];
	pw_loop_enter(P.loop);
	for (;;) {
		while (sd_bus_process(P.bus, NULL) > 0) {}
		wl_display_flush(P.dpy);
		fds[0] = (struct pollfd){ wl_display_get_fd(P.dpy), POLLIN, 0 };
		fds[1] = (struct pollfd){ sd_bus_get_fd(P.bus), sd_bus_get_events(P.bus), 0 };
		fds[2] = (struct pollfd){ pw_loop_get_fd(P.loop), POLLIN, 0 };
		bool idle = !P.casts && !P.busy;
		int to = idle ? 1000 * (IDLE_EXIT - (int)(time(NULL) - P.idle_since)) : -1;
		if (idle && to <= 0) break;
		if (poll(fds, 3, to) < 0 && errno != EINTR) break;
		if (fds[0].revents & POLLIN) { if (wl_display_dispatch(P.dpy) < 0) break; }
		else if (fds[0].revents & (POLLERR | POLLHUP)) break;
		if (fds[2].revents & POLLIN) pw_loop_iterate(P.loop, 0);
	}
	pw_loop_leave(P.loop);
	fprintf(stderr, "xde-portal: idle, exiting\n");
	while (P.casts) cast_free(P.casts, true);
	sd_bus_flush_close_unref(P.bus);
	if (P.core) pw_core_disconnect(P.core);
	pw_context_destroy(P.ctx);
	pw_loop_destroy(P.loop);
	wl_display_disconnect(P.dpy);
	return 0;
}
