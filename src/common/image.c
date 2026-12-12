/* PNG + JPEG decoding to XRGB8888/ARGB8888 (little endian), shared by the
 * compositor (wallpaper) and Settings (thumbnails). */
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <jpeglib.h>
#include <png.h>
#include "image.h"

#define MAXDIM 16384

static uint32_t *load_png(const char *path, int *w, int *h) {
	png_image img = { .version = PNG_IMAGE_VERSION };
	if (!png_image_begin_read_from_file(&img, path)) return NULL;
	img.format = PNG_FORMAT_BGRA; /* = little endian ARGB32 */
	if (img.width > MAXDIM || img.height > MAXDIM) { png_image_free(&img); return NULL; }
	uint32_t *px = malloc((size_t)img.width * img.height * 4);
	if (!px || !png_image_finish_read(&img, NULL, px, 0, NULL)) { free(px); png_image_free(&img); return NULL; }
	*w = img.width;
	*h = img.height;
	return px;
}

static jmp_buf jerr;
static void jpeg_fail(j_common_ptr ci) { longjmp(jerr, 1); }

static uint32_t *load_jpeg(const char *path, int *w, int *h, int min_side) {
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	struct jpeg_decompress_struct ci;
	struct jpeg_error_mgr err;
	ci.err = jpeg_std_error(&err);
	/* libjpeg's default error_exit calls exit(): a broken file must not end the session */
	err.error_exit = jpeg_fail;
	uint32_t *volatile px = NULL;
	if (setjmp(jerr)) {
		jpeg_destroy_decompress(&ci);
		fclose(f);
		free(px);
		return NULL;
	}
	jpeg_create_decompress(&ci);
	jpeg_stdio_src(&ci, f);
	jpeg_read_header(&ci, TRUE);
	/* thumbnails: let the DCT drop resolution (1/2..1/8) while it stays >= min_side */
	if (min_side > 0) {
		ci.scale_num = 1;
		ci.scale_denom = 1;
		while (ci.scale_denom < 8 && ci.image_width / (ci.scale_denom * 2) >= (unsigned)min_side &&
				ci.image_height / (ci.scale_denom * 2) >= (unsigned)min_side) ci.scale_denom *= 2;
	}
	ci.out_color_space = JCS_EXT_BGRX;
	jpeg_start_decompress(&ci);
	if (ci.output_width > MAXDIM || ci.output_height > MAXDIM ||
			!(px = malloc((size_t)ci.output_width * ci.output_height * 4)))
		longjmp(jerr, 1);
	while (ci.output_scanline < ci.output_height) {
		JSAMPROW row = (JSAMPROW)(px + (size_t)ci.output_scanline * ci.output_width);
		jpeg_read_scanlines(&ci, &row, 1);
	}
	*w = ci.output_width;
	*h = ci.output_height;
	jpeg_finish_decompress(&ci);
	jpeg_destroy_decompress(&ci);
	fclose(f);
	return px;
}

uint32_t *image_load(const char *path, int *w, int *h, int min_side) {
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	unsigned char sig[4] = {0};
	size_t n = fread(sig, 1, 4, f);
	fclose(f);
	if (n == 4 && sig[0] == 0x89 && sig[1] == 'P') return load_png(path, w, h);
	if (n >= 2 && sig[0] == 0xff && sig[1] == 0xd8) return load_jpeg(path, w, h, min_side);
	return NULL;
}

