/* Planar YUV to RGB, with the tiles, the crop, the rotation and the mirror of a photograph. No GPAC here. */
#ifndef YUVRGB_H
#define YUVRGB_H
#include <stddef.h>

typedef struct
{
	unsigned width, height;
	unsigned sub_x, sub_y; /* 1 when the chroma planes have half the columns, half the rows */
	unsigned depth;		   /* 8, or 9 to 12 in little-endian 16-bit words */
	size_t stride[3];	   /* in bytes */
	const unsigned char *plane[3];
} YuvPicture;

typedef struct
{
	unsigned matrix; /* matrix coefficients of ISO/IEC 23091-2 */
	int full_range;
	/* in this order: crop, counter-clockwise rotation in quarter turns, mirror */
	unsigned crop_x, crop_y, crop_w, crop_h;
	unsigned rotation;
	int mirror; /* 0 none, 1 top and bottom exchanged, 2 left and right exchanged */
} YuvShow;

/* rgb holds crop_w * crop_h * 3 bytes; an odd rotation exchanges width and height. Returns 0, or -1 without memory. */
int yuv_to_rgb(const YuvPicture *pic, const YuvShow *show, unsigned char *rgb);

/* Copies a tile into a picture that owns its planes, at x, y (even where the chroma is halved); what goes beyond is dropped. */
void yuv_put_tile(const YuvPicture *pic, unsigned x, unsigned y, const YuvPicture *tile);
#endif
