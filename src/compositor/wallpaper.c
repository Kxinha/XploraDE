/* Wallpaper: "wallpaper = /path.png|jpg" in xde.conf. The file is decoded
 * only when the path or the monitor layout changes, scaled once per output
 * (cover, bilinear) into a plain memory buffer, and the decoded original is
 * freed right away. Nothing redraws it after that: the scene just shows it. */
#include "xde.h"
#include <math.h>
#include <malloc.h>
#include <drm_fourcc.h>
#include "../common/image.h"

struct membuf {
	struct wlr_buffer base;
	uint32_t *px;
	size_t stride;
};
static void mb_destroy(struct wlr_buffer *b) {
	struct membuf *m = wl_container_of(b, m, base);
	wlr_buffer_finish(b);
	free(m->px);
	free(m);
}
static bool mb_begin(struct wlr_buffer *b, uint32_t flags, void **data, uint32_t *fmt, size_t *stride) {
	struct membuf *m = wl_container_of(b, m, base);
	if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) return false;
	*data = m->px;
	*fmt = DRM_FORMAT_XRGB8888;
	*stride = m->stride;
	return true;
}
static void mb_end(struct wlr_buffer *b) {}
static const struct wlr_buffer_impl mb_impl = {
	.destroy = mb_destroy, .begin_data_ptr_access = mb_begin, .end_data_ptr_access = mb_end,
};

void wallpaper_update(struct xde_server *server, bool reload) {
	if (reload) {
		char p[512];
		themefile_conf_get(server->config_path, "wallpaper", p, sizeof(p), "");
		if (!strcmp(p, server->wall_path)) return;
		snprintf(server->wall_path, sizeof(server->wall_path), "%s", p);
	}
	if (!server->wall_tree) return;
	struct wlr_scene_node *n, *tmp;
	wl_list_for_each_safe(n, tmp, &server->wall_tree->children, link) wlr_scene_node_destroy(n);
	if (!server->wall_path[0] || wl_list_empty(&server->outputs)) return;
	int iw = 0, ih = 0;
	uint32_t *src = image_load(server->wall_path, &iw, &ih, 0);
	if (!src) { wlr_log(WLR_ERROR, "wallpaper: cannot read %s", server->wall_path); return; }
	pixman_image_t *si = pixman_image_create_bits(PIXMAN_x8r8g8b8, iw, ih, src, iw * 4);
	pixman_image_set_filter(si, PIXMAN_FILTER_BILINEAR, NULL, 0);
	struct xde_output *xo;
	wl_list_for_each(xo, &server->outputs, link) {
		struct wlr_box box;
		wlr_output_layout_get_box(server->output_layout, xo->wlr_output, &box);
		if (wlr_box_empty(&box)) continue;
		/* pixel size of the output (HiDPI gets a sharp wallpaper) */
		int ow, oh;
		wlr_output_transformed_resolution(xo->wlr_output, &ow, &oh);
		if (ow <= 0 || oh <= 0) { ow = box.width; oh = box.height; }
		struct membuf *m = calloc(1, sizeof(*m));
		m->stride = (size_t)ow * 4;
		m->px = malloc(m->stride * oh);
		if (!m->px) { free(m); continue; }
		/* cover: scale to fill, crop the overflow evenly */
		double k = fmax((double)ow / iw, (double)oh / ih);
		double ox = (iw * k - ow) / 2, oy = (ih * k - oh) / 2;
		pixman_transform_t t;
		pixman_transform_init_scale(&t, pixman_double_to_fixed(1 / k), pixman_double_to_fixed(1 / k));
		pixman_transform_translate(&t, NULL, pixman_double_to_fixed(ox / k), pixman_double_to_fixed(oy / k));
		pixman_image_set_transform(si, &t);
		pixman_image_t *di = pixman_image_create_bits(PIXMAN_x8r8g8b8, ow, oh, m->px, m->stride);
		pixman_image_composite32(PIXMAN_OP_SRC, si, NULL, di, 0, 0, 0, 0, 0, 0, ow, oh);
		pixman_image_unref(di);
		wlr_buffer_init(&m->base, &mb_impl, ow, oh);
		struct wlr_scene_buffer *sb = wlr_scene_buffer_create(server->wall_tree, &m->base);
		wlr_buffer_drop(&m->base); /* the scene holds it now */
		if (!sb) continue;
		wlr_scene_buffer_set_dest_size(sb, box.width, box.height);
		wlr_scene_node_set_position(&sb->node, box.x, box.y);
	}
	pixman_image_unref(si);
	free(src);
	/* give the decoder's freed pages back, the session stays small */
	malloc_trim(0);
}
