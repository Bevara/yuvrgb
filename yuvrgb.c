#include "yuvrgb.h"

#include <stdlib.h>
#include <string.h>

static int sample(const unsigned char *row, unsigned x, unsigned wide)
{
	return wide ? row[2 * x] | (row[2 * x + 1] << 8) : row[x];
}

/* One row of a chroma plane at the full width. The samples of a halved plane are
 * between two rows of luma, and above the even columns: the usual place in
 * MPEG, that HEVC and AV1 take when nothing is said. */
static void chroma_row(const YuvPicture *pic, unsigned c, unsigned y, int *out)
{
	unsigned wide = pic->depth > 8, w = pic->width, x;
	unsigned cw = pic->sub_x ? (w + 1) / 2 : w, ch = pic->sub_y ? (pic->height + 1) / 2 : pic->height;
	unsigned near = pic->sub_y ? y / 2 : y, far = near;
	const unsigned char *a, *b;

	if (pic->sub_y)
		far = (y & 1) ? (near + 1 < ch ? near + 1 : near) : (near ? near - 1 : 0);
	a = pic->plane[c] + near * pic->stride[c];
	b = pic->plane[c] + far * pic->stride[c];
	if (!pic->sub_x)
	{
		for (x = 0; x < w; x++)
			out[x] = (3 * sample(a, x, wide) + sample(b, x, wide) + 2) >> 2;
		return;
	}
	{
		int v = 3 * sample(a, 0, wide) + sample(b, 0, wide);
		for (x = 0; x < cw; x++)
		{
			int next = x + 1 < cw ? 3 * sample(a, x + 1, wide) + sample(b, x + 1, wide) : v;
			out[2 * x] = (v + 2) >> 2;
			if (2 * x + 1 < w)
				out[2 * x + 1] = (v + next + 4) >> 3;
			v = next;
		}
	}
}

static unsigned char clip(int v)
{
	return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
}

int yuv_to_rgb(const YuvPicture *pic, const YuvShow *show, unsigned char *rgb)
{
	double kr = 0.299, kb = 0.114, kg, ys, cs;
	int cy, crv, cbu, cgu, cgv, shift, half, black, mid;
	unsigned w = show->crop_w, h = show->crop_h, x, y, wide = pic->depth > 8;
	unsigned ow = (show->rotation & 1) ? h : w, oh = (show->rotation & 1) ? w : h;
	ptrdiff_t step_x, step_y, start;
	int *u = (int *)malloc(sizeof(int) * 2 * ((size_t)pic->width + 1)), *v = u + pic->width + 1;

	if (!u)
		return -1;
	switch (show->matrix)
	{
	case 1: kr = 0.2126; kb = 0.0722; break;
	case 4: kr = 0.30; kb = 0.11; break;
	case 7: kr = 0.212; kb = 0.087; break;
	case 9:
	case 10: kr = 0.2627; kb = 0.0593; break;
	}
	kg = 1 - kr - kb;
	ys = show->full_range ? 1 : 255.0 / 219;
	cs = show->full_range ? 1 : 255.0 / 224;
	shift = 14 + (int)pic->depth - 8;
	half = 1 << (shift - 1);
	/* at 10 bits full range is 1023, not 4 * 255 */
	if (show->full_range)
		ys = cs = 255.0 * (1 << (pic->depth - 8)) / ((1 << pic->depth) - 1);
	cy = (int)(ys * 16384 + 0.5);
	crv = (int)(cs * 2 * (1 - kr) * 16384 + 0.5);
	cbu = (int)(cs * 2 * (1 - kb) * 16384 + 0.5);
	cgu = (int)(cs * 2 * kb * (1 - kb) / kg * 16384 + 0.5);
	cgv = (int)(cs * 2 * kr * (1 - kr) / kg * 16384 + 0.5);
	black = show->full_range ? 0 : 16 << (pic->depth - 8);
	mid = 128 << (pic->depth - 8);

	/* where the first pixel goes, and the step from one to the next */
	switch (show->rotation & 3)
	{
	case 0: start = 0; step_x = 1; step_y = ow; break;
	case 1: start = (ptrdiff_t)(oh - 1) * ow; step_x = -(ptrdiff_t)ow; step_y = 1; break;
	case 2: start = (ptrdiff_t)oh * ow - 1; step_x = -1; step_y = -(ptrdiff_t)ow; break;
	default: start = ow - 1; step_x = ow; step_y = -1; break;
	}
	if (show->mirror)
	{
		/* the column (or the row) counted from the other side */
		ptrdiff_t sx = start % ow, sy = start / ow;
		int across = (show->rotation & 1) ? 0 : 1; /* step_x moves along a row */
		if (show->mirror == 2)
		{
			sx = (ptrdiff_t)ow - 1 - sx;
			if (across) step_x = -step_x; else step_y = -step_y;
		}
		else
		{
			sy = (ptrdiff_t)oh - 1 - sy;
			if (across) step_y = -step_y; else step_x = -step_x;
		}
		start = sy * ow + sx;
	}

	for (y = 0; y < h; y++)
	{
		const unsigned char *luma = pic->plane[0] + (size_t)(show->crop_y + y) * pic->stride[0];
		unsigned char *o = rgb + (start + (ptrdiff_t)y * step_y) * 3;
		chroma_row(pic, 1, show->crop_y + y, u);
		chroma_row(pic, 2, show->crop_y + y, v);
		for (x = 0; x < w; x++, o += step_x * 3)
		{
			unsigned sx = show->crop_x + x;
			int l = sample(luma, sx, wide), cb = u[sx], cr = v[sx];
			if (!show->matrix)
			{
				/* green, blue and red as they are */
				o[0] = clip((cy * (cr - black) + half) >> shift);
				o[1] = clip((cy * (l - black) + half) >> shift);
				o[2] = clip((cy * (cb - black) + half) >> shift);
				continue;
			}
			l = cy * (l - black) + half;
			cb -= mid;
			cr -= mid;
			o[0] = clip((l + crv * cr) >> shift);
			o[1] = clip((l - cgu * cb - cgv * cr) >> shift);
			o[2] = clip((l + cbu * cb) >> shift);
		}
	}
	free(u);
	return 0;
}

void yuv_put_tile(const YuvPicture *pic, unsigned x, unsigned y, const YuvPicture *tile)
{
	unsigned c, size = pic->depth > 8 ? 2 : 1;
	if (x >= pic->width || y >= pic->height)
		return;
	for (c = 0; c < 3; c++)
	{
		unsigned sx = c ? pic->sub_x : 0, sy = c ? pic->sub_y : 0, row;
		unsigned px = x >> sx, py = y >> sy;
		unsigned pw = (pic->width + sx) >> sx, ph = (pic->height + sy) >> sy;
		unsigned w = (tile->width + sx) >> sx, h = (tile->height + sy) >> sy;
		if (px >= pw || py >= ph)
			continue;
		if (w > pw - px)
			w = pw - px;
		if (h > ph - py)
			h = ph - py;
		for (row = 0; row < h; row++)
			memcpy((unsigned char *)pic->plane[c] + (size_t)(py + row) * pic->stride[c] + (size_t)px * size,
				   tile->plane[c] + (size_t)row * tile->stride[c], (size_t)w * size);
	}
}
