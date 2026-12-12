#ifndef XDE_IMAGE_H
#define XDE_IMAGE_H
#include <stdint.h>
/* Decodes a PNG or JPEG (by magic, not by name). min_side > 0 lets JPEG decode
 * at a reduced size that still has both sides >= min_side. malloc'd, or NULL. */
uint32_t *image_load(const char *path, int *w, int *h, int min_side);
#endif
