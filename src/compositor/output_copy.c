#define _GNU_SOURCE
/* Some discrete GPUs can sample linear buffers but cannot render into them.
 * Keep the normal renderer (and its texture cache) for the entire scene.
 * Only on a secondary output with no compatible swapchain, transfer damage
 * into a mappable linear buffer allocated by the receiving DRM device. */
#include "xde.h"
#include <sys/mman.h>
#include <unistd.h>
#include <drm_fourcc.h>
#include <wlr/backend/drm.h>
#include <wlr/render/pixman.h>
#include <wlr/render/swapchain.h>

struct output_copy {
	struct wlr_allocator *linear;
	struct wlr_swapchain *src, *dst;
	struct wlr_damage_ring damage;
	struct wlr_buffer *last; /* last frame shown, for xde-shot (screencopy cannot read it) */
};

void output_copy_finish(struct xde_output *o) {
	struct output_copy *c = o->copy;
	if (!c) return;
	wlr_damage_ring_finish(&c->damage);
	if (c->last) wlr_buffer_unlock(c->last);
	wlr_swapchain_destroy(c->src);
	wlr_swapchain_destroy(c->dst);
	wlr_allocator_destroy(c->linear);
	free(c);
	o->copy = NULL;
}

static bool prepare_copy(struct xde_output *o, int w, int h) {
	struct wlr_output *wo = o->wlr_output;
	if (o->copy && o->copy->src->width == w && o->copy->src->height == h) return true;
	output_copy_finish(o);
	if (w <= 0 || h <= 0) return false;
	/* Pixman requests CPU-mappable buffers from wlroots. It does not draw. */
	struct wlr_renderer *pix = wlr_pixman_renderer_create();
	if (!pix) return false;
	struct wlr_allocator *alloc = wlr_allocator_autocreate(wo->backend, pix);
	wlr_renderer_destroy(pix);
	if (!alloc) return false;
	struct output_copy *c = calloc(1, sizeof(*c));
	if (!c) { wlr_allocator_destroy(alloc); return false; }
	o->copy = c;
	c->linear = alloc;
	wlr_damage_ring_init(&c->damage);
	uint64_t linear = DRM_FORMAT_MOD_LINEAR, implicit = DRM_FORMAT_MOD_INVALID;
	struct wlr_drm_format dst = { .format = DRM_FORMAT_XRGB8888, .len = 1, .capacity = 1, .modifiers = &linear };
	struct wlr_drm_format src = dst;
	src.modifiers = &implicit;
	/* RGBA readback works even without the optional BGRA GLES extension. */
	const struct wlr_drm_format_set *formats = wlr_output_get_primary_formats(wo, alloc->buffer_caps);
	if (!formats || wlr_drm_format_set_has(formats, DRM_FORMAT_XBGR8888, linear))
		dst.format = DRM_FORMAT_XBGR8888;
	else if (wlr_drm_format_set_has(formats, DRM_FORMAT_ABGR8888, linear))
		dst.format = DRM_FORMAT_ABGR8888;
	/* Prefer a format already known to work on the rendering GPU. */
	struct xde_output *other;
	wl_list_for_each(other, &o->server->outputs, link) {
		struct wlr_swapchain *sc = other->wlr_output->swapchain;
		if (sc && !other->copy) { src = sc->format; break; }
	}
	c->src = wlr_swapchain_create(wo->allocator, w, h, &src);
	c->dst = wlr_swapchain_create(alloc, w, h, &dst);
	if (!c->src || !c->dst) { output_copy_finish(o); return false; }
	return true;
}

static bool transfer(struct xde_output *o, struct wlr_output_state *st) {
	struct output_copy *c = o->copy;
	struct wlr_buffer *dst = wlr_swapchain_acquire(c->dst);
	if (!dst) return false;
	void *data;
	uint32_t fmt;
	size_t stride;
	bool ok = wlr_buffer_begin_data_ptr_access(dst, WLR_BUFFER_DATA_PTR_ACCESS_WRITE,
		&data, &fmt, &stride);
	if (ok) {
		pixman_region32_t damage;
		pixman_region32_init(&damage);
		wlr_damage_ring_add(&c->damage, &st->damage);
		wlr_damage_ring_rotate_buffer(&c->damage, dst, &damage);
		pixman_box32_t *box = pixman_region32_extents(&damage);
		struct wlr_box rect = { box->x1, box->y1, box->x2 - box->x1, box->y2 - box->y1 };
		if (!wlr_box_empty(&rect)) {
			struct wlr_texture *tex = wlr_texture_from_buffer(o->server->renderer, st->buffer);
			ok = tex && wlr_texture_read_pixels(tex, &(struct wlr_texture_read_pixels_options){
				.data = data, .format = fmt, .stride = stride, .dst_x = rect.x, .dst_y = rect.y,
				.src_box = rect });
			if (tex) wlr_texture_destroy(tex);
		}
		pixman_region32_fini(&damage);
		wlr_buffer_end_data_ptr_access(dst);
	}
	if (ok) {
		wlr_output_state_set_buffer(st, dst);
		if (c->last) wlr_buffer_unlock(c->last);
		c->last = wlr_buffer_lock(dst);
	} else wlr_damage_ring_add_whole(&c->damage);
	wlr_buffer_unlock(dst);
	return ok;
}

bool output_copy_frame(struct xde_output *o, struct wlr_scene_output *so, struct wlr_output_state *st) {
	struct wlr_output *wo = o->wlr_output;
	if (!prepare_copy(o, wo->width, wo->height)) return false;
	if (!wlr_scene_output_build_state(so, st, &(struct wlr_scene_output_state_options){
			.swapchain = o->copy->src })) return false;
	/* Direct scanout has already passed the backend's import test. */
	return !wlr_swapchain_has_buffer(o->copy->src, st->buffer) || transfer(o, st);
}

static bool try_modeset(struct xde_output *o, struct wlr_output_state *st, bool test) {
	struct wlr_output *wo = o->wlr_output;
	bool secondary = wlr_output_is_drm(wo) && wlr_drm_backend_get_parent(wo->backend);
	const char *simulate = wlr_output_is_headless(wo) ? getenv("XDE_HEADLESS_COPY") : NULL;
	bool force = simulate && !strcmp(simulate, wo->name);
	if (!st->enabled || (!force && !o->copy)) {
		if (test ? wlr_output_test_state(wo, st) : wlr_output_commit_state(wo, st)) {
			if (!test && !st->enabled) output_copy_finish(o);
			return true;
		}
		if (!secondary || !st->enabled) return false;
		/* Try the remaining common 8-bit formats before resorting to readback. */
		uint32_t formats[] = { DRM_FORMAT_ARGB8888, DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888 };
		for (size_t i = 0; i < sizeof(formats) / sizeof(*formats); i++) {
			wlr_output_state_set_render_format(st, formats[i]);
			if (test ? wlr_output_test_state(wo, st) : wlr_output_commit_state(wo, st)) return true;
		}
		st->committed &= ~WLR_OUTPUT_STATE_RENDER_FORMAT;
	}
	if (o->copy && wo->enabled && ((st->mode && st->mode == wo->current_mode) ||
			(!st->mode && !wo->current_mode && st->custom_mode.width == wo->width &&
			 st->custom_mode.height == wo->height && st->custom_mode.refresh == wo->refresh)))
		return test ? wlr_output_test_state(wo, st) : wlr_output_commit_state(wo, st);
	int w = wo->width, h = wo->height;
	if (st->committed & WLR_OUTPUT_STATE_MODE) {
		w = st->mode ? st->mode->width : st->custom_mode.width;
		h = st->mode ? st->mode->height : st->custom_mode.height;
	}
	if (!o->copy) wlr_log(WLR_INFO, "%s: using linear output copy", wo->name);
	if (!prepare_copy(o, w, h)) return false;
	/* Exercise allocation, rendering, readback and import before advertising
	 * this output. The initial frame must not contain old desktop pixels. */
	struct wlr_buffer *buf = wlr_swapchain_acquire(o->copy->src);
	if (!buf) return false;
	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(wo->renderer, buf, NULL);
	bool ok = false;
	if (pass) {
		wlr_render_pass_add_rect(pass, &(struct wlr_render_rect_options){
			.color = { 0, 0, 0, 1 }, .blend_mode = WLR_RENDER_BLEND_MODE_NONE });
		if (wlr_render_pass_submit(pass)) {
			wlr_output_state_set_buffer(st, buf);
			wlr_damage_ring_add_whole(&o->copy->damage);
			ok = transfer(o, st) && (test ? wlr_output_test_state(wo, st) : wlr_output_commit_state(wo, st));
		}
	}
	wlr_buffer_unlock(buf);
	return ok;
}

bool output_modeset(struct xde_output *o, struct wlr_output_state *st, bool test) {
	/* A test must never clear or resize the live compositor buffers. */
	if (test && st->enabled) {
		struct xde_output trial = { .server = o->server, .wlr_output = o->wlr_output };
		bool ok = try_modeset(&trial, st, true);
		output_copy_finish(&trial);
		return ok;
	}
	return try_modeset(o, st, test);
}

/* Copy the last shown frame of a linear copy output into a memfd (xde-shot fallback). */
int output_copy_snapshot(struct xde_output *o, int *w, int *h, int *stride, uint32_t *shm_fmt) {
	struct output_copy *c = o->copy;
	if (!c || !c->last) return -1;
	if (pointer_hide(o)) { /* the last frame has the mouse pointer in it: draw one without, not shown */
		struct wlr_scene_output *so = wlr_scene_get_scene_output(o->server->scene, o->wlr_output);
		struct wlr_output_state st;
		wlr_output_state_init(&st);
		if (so) output_copy_frame(o, so, &st);
		wlr_output_state_finish(&st);
		pointer_unhide(o);
	}
	void *data;
	uint32_t fmt;
	size_t st;
	if (!wlr_buffer_begin_data_ptr_access(c->last, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &fmt, &st)) return -1;
	int fd = -1;
	size_t size = st * c->last->height;
	/* wl_shm codes: same as DRM fourcc except the two 8888 classics */
	uint32_t sf = fmt == DRM_FORMAT_XRGB8888 ? 1 : fmt == DRM_FORMAT_ARGB8888 ? 0 : fmt;
	if (fmt == DRM_FORMAT_XRGB8888 || fmt == DRM_FORMAT_ARGB8888 || fmt == DRM_FORMAT_XBGR8888 || fmt == DRM_FORMAT_ABGR8888) {
		fd = memfd_create("xde-shot", MFD_CLOEXEC);
		if (fd >= 0 && (ftruncate(fd, size) < 0 || write(fd, data, size) != (ssize_t)size)) { close(fd); fd = -1; }
	}
	wlr_buffer_end_data_ptr_access(c->last);
	*w = c->last->width; *h = c->last->height; *stride = st; *shm_fmt = sf;
	return fd;
}
