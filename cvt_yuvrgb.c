/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / YUV to RGB converter, for still pictures.
 *
 *  A video decoder gives planar YUV, an <img> shows RGB. This filter is what
 *  lets libde265 decode a photograph: it converts the colours with the matrix
 *  and the range that the source declares, and puts the picture as it is meant
 *  to be seen - tiles together, crop, rotation, mirror (see yuvrgb.h).
 *
 *  The session inserts it by itself: its pixel formats carry
 *  GF_CAPFLAG_RECONFIG and it has a reconfigure_output, as rgbyuv.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>

#include "yuvrgb.h"

/* set by heifdmx: tiles by row and by column, size of the whole picture */
#define PID_GRID_COLS GF_4CC('H', 'G', 'C', 'O')
#define PID_GRID_ROWS GF_4CC('H', 'G', 'R', 'O')
#define PID_GRID_WIDTH GF_4CC('H', 'G', 'W', 'D')
#define PID_GRID_HEIGHT GF_4CC('H', 'G', 'H', 'T')

typedef struct
{
	GF_FilterPid *ipid, *opid;
	YuvPicture in, whole;
	YuvShow show;
	u32 cols, rows;		 /* 0 for a video */
	u32 full_w, full_h;	 /* of a picture in tiles */
	u32 nb_done;
	u8 *planes;
	Bool sent;
} GF_YUVRGBCtx;

static u32 uint_prop(GF_FilterPid *pid, u32 code, u32 otherwise)
{
	const GF_PropertyValue *p = gf_filter_pid_get_property(pid, code);
	return p ? p->value.uint : otherwise;
}

/* Crop box from the clean aperture: a size, and the offset of its centre from that of the picture. */
static void set_crop(GF_YUVRGBCtx *ctx, u32 w, u32 h)
{
	const GF_PropertyValue *pw = gf_filter_pid_get_property(ctx->ipid, GF_PROP_PID_CLAP_W);
	const GF_PropertyValue *ph = gf_filter_pid_get_property(ctx->ipid, GF_PROP_PID_CLAP_H);
	const GF_PropertyValue *px = gf_filter_pid_get_property(ctx->ipid, GF_PROP_PID_CLAP_X);
	const GF_PropertyValue *py = gf_filter_pid_get_property(ctx->ipid, GF_PROP_PID_CLAP_Y);
	ctx->show.crop_x = ctx->show.crop_y = 0;
	ctx->show.crop_w = w;
	ctx->show.crop_h = h;
	if (pw && ph && px && py && pw->value.frac.den && ph->value.frac.den && px->value.frac.den && py->value.frac.den)
	{
		Double cw = (Double)pw->value.frac.num / pw->value.frac.den, ch = (Double)ph->value.frac.num / ph->value.frac.den;
		Double x = (Double)px->value.frac.num / px->value.frac.den + (w - cw) / 2;
		Double y = (Double)py->value.frac.num / py->value.frac.den + (h - ch) / 2;
		/* a box that is not inside the picture is not a crop */
		if (cw >= 1 && ch >= 1 && x >= 0 && y >= 0 && x + cw <= w && y + ch <= h)
		{
			ctx->show.crop_x = (u32)x;
			ctx->show.crop_y = (u32)y;
			ctx->show.crop_w = (u32)cw;
			ctx->show.crop_h = (u32)ch;
		}
	}
}

static GF_Err yuvrgb_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	GF_YUVRGBCtx *ctx = (GF_YUVRGBCtx *)gf_filter_get_udta(filter);
	u32 w, h, ow, oh, size, still;

	if (is_remove)
	{
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;
	ctx->ipid = pid;

	memset(&ctx->in, 0, sizeof(ctx->in));
	ctx->in.depth = 8;
	switch (uint_prop(pid, GF_PROP_PID_PIXFMT, 0))
	{
	case GF_PIXEL_YUV_10: ctx->in.depth = 10; /* fallthrough */
	case GF_PIXEL_YUV: ctx->in.sub_x = ctx->in.sub_y = 1; break;
	case GF_PIXEL_YUV422_10: ctx->in.depth = 10; /* fallthrough */
	case GF_PIXEL_YUV422: ctx->in.sub_x = 1; break;
	case GF_PIXEL_YUV444_10: ctx->in.depth = 10; /* fallthrough */
	case GF_PIXEL_YUV444: break;
	default: return GF_NOT_SUPPORTED;
	}
	size = ctx->in.depth > 8 ? 2 : 1;
	ctx->in.width = w = uint_prop(pid, GF_PROP_PID_WIDTH, 0);
	ctx->in.height = h = uint_prop(pid, GF_PROP_PID_HEIGHT, 0);
	ctx->in.stride[0] = uint_prop(pid, GF_PROP_PID_STRIDE, 0);
	if (ctx->in.stride[0] < (size_t)w * size)
		ctx->in.stride[0] = (size_t)w * size;
	ctx->in.stride[1] = uint_prop(pid, GF_PROP_PID_STRIDE_UV, 0);
	if (!ctx->in.stride[1])
		ctx->in.stride[1] = ctx->in.sub_x ? (ctx->in.stride[0] / size + 1) / 2 * size : ctx->in.stride[0];
	ctx->in.stride[2] = ctx->in.stride[1];

	ctx->cols = uint_prop(pid, PID_GRID_COLS, 0);
	ctx->rows = uint_prop(pid, PID_GRID_ROWS, 0);
	ctx->full_w = uint_prop(pid, PID_GRID_WIDTH, 0);
	ctx->full_h = uint_prop(pid, PID_GRID_HEIGHT, 0);
	still = ctx->cols && ctx->rows;
	if (still && ctx->full_w && ctx->full_h)
	{
		/* a tile, or a picture padded to whole coding blocks */
		w = ctx->full_w;
		h = ctx->full_h;
	}

	/* nothing said: a photograph is BT.601 in full range, a video depends on its size */
	ctx->show.matrix = uint_prop(pid, GF_PROP_PID_COLR_MX, 2);
	if (ctx->show.matrix == 2)
		ctx->show.matrix = (still || h < 720) ? 6 : 1;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_COLR_RANGE);
	ctx->show.full_range = p ? p->value.boolean : still;
	ctx->show.rotation = uint_prop(pid, GF_PROP_PID_ROTATE, 0) & 3;
	ctx->show.mirror = (int)uint_prop(pid, GF_PROP_PID_MIRROR, 0);
	if (ctx->show.mirror > 2)
		ctx->show.mirror = 0;
	set_crop(ctx, w, h);

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);
	gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_PIXFMT, &PROP_UINT(GF_PIXEL_RGB));
	ow = (ctx->show.rotation & 1) ? ctx->show.crop_h : ctx->show.crop_w;
	oh = (ctx->show.rotation & 1) ? ctx->show.crop_w : ctx->show.crop_h;
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_WIDTH, &PROP_UINT(ow));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_HEIGHT, &PROP_UINT(oh));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE, &PROP_UINT(ow * 3));
	/* done here, or no longer true of RGB */
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STRIDE_UV, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_ROTATE, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_MIRROR, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CLAP_W, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CLAP_H, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CLAP_X, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CLAP_Y, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_MX, &PROP_UINT(0));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_COLR_RANGE, &PROP_BOOL(GF_TRUE));
	if (still)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NB_FRAMES, &PROP_UINT(1));
	return GF_OK;
}

static GF_Err send_rgb(GF_YUVRGBCtx *ctx, const YuvPicture *pic, GF_FilterPacket *from)
{
	u8 *output;
	GF_FilterPacket *dst;
	u64 size = (u64)ctx->show.crop_w * ctx->show.crop_h * 3;
	if (!size || size > 0x7FFFFFFF)
		return GF_NOT_SUPPORTED;
	dst = gf_filter_pck_new_alloc(ctx->opid, (u32)size, &output);
	if (!dst)
		return GF_OUT_OF_MEM;
	if (yuv_to_rgb(pic, &ctx->show, output))
	{
		gf_filter_pck_discard(dst);
		return GF_OUT_OF_MEM;
	}
	if (from)
		gf_filter_pck_merge_properties(from, dst);
	else
		gf_filter_pck_set_cts(dst, 0);
	gf_filter_pck_set_sap(dst, GF_FILTER_SAP_1);
	return gf_filter_pck_send(dst);
}

/* Room for the whole picture, black until its tiles come. */
static GF_Err new_whole(GF_YUVRGBCtx *ctx)
{
	YuvPicture *pic = &ctx->whole;
	u32 size = ctx->in.depth > 8 ? 2 : 1, i;
	size_t luma, chroma;

	*pic = ctx->in;
	pic->width = ctx->full_w;
	pic->height = ctx->full_h;
	pic->stride[0] = (size_t)pic->width * size;
	pic->stride[1] = pic->stride[2] = (size_t)((pic->width + pic->sub_x) >> pic->sub_x) * size;
	luma = pic->stride[0] * pic->height;
	chroma = pic->stride[1] * ((pic->height + pic->sub_y) >> pic->sub_y);
	if (luma > 0x30000000)
		return GF_NOT_SUPPORTED;
	ctx->planes = gf_malloc(luma + 2 * chroma);
	if (!ctx->planes)
		return GF_OUT_OF_MEM;
	memset(ctx->planes, 0, luma);
	if (size == 1)
		memset(ctx->planes + luma, 128, 2 * chroma);
	else
		for (i = 0; i < chroma; i++) /* two planes of 16-bit words */
			((u16 *)(ctx->planes + luma))[i] = 128 << (ctx->in.depth - 8);
	pic->plane[0] = ctx->planes;
	pic->plane[1] = ctx->planes + luma;
	pic->plane[2] = ctx->planes + luma + chroma;
	return GF_OK;
}

static GF_Err yuvrgb_process(GF_Filter *filter)
{
	GF_FilterPacket *pck;
	const u8 *data;
	u32 size, tile;
	size_t luma, chroma;
	GF_Err e = GF_OK;
	GF_YUVRGBCtx *ctx = (GF_YUVRGBCtx *)gf_filter_get_udta(filter);

	if (!ctx->ipid)
		return GF_EOS;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			if (ctx->planes && !ctx->sent)
			{
				GF_LOG(GF_LOG_WARNING, GF_LOG_MEDIA, ("[YUVRGB] %u tiles of %u came\n", ctx->nb_done, ctx->cols * ctx->rows));
				ctx->sent = GF_TRUE;
				e = send_rgb(ctx, &ctx->whole, NULL);
			}
			gf_filter_pid_set_eos(ctx->opid);
			return e ? e : GF_EOS;
		}
		return GF_OK;
	}
	data = gf_filter_pck_get_data(pck, &size);
	luma = ctx->in.stride[0] * ctx->in.height;
	chroma = ctx->in.stride[1] * ((ctx->in.height + ctx->in.sub_y) >> ctx->in.sub_y);
	if (!data || !luma || size < luma + 2 * chroma)
	{
		GF_LOG(GF_LOG_ERROR, GF_LOG_MEDIA, ("[YUVRGB] Picture of %u bytes for %ux%u\n", size, ctx->in.width, ctx->in.height));
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_NON_COMPLIANT_BITSTREAM;
	}
	ctx->in.plane[0] = data;
	ctx->in.plane[1] = data + luma;
	ctx->in.plane[2] = data + luma + chroma;

	if (!ctx->cols || !ctx->rows || !ctx->full_w || !ctx->full_h)
	{
		e = send_rgb(ctx, &ctx->in, pck);
		gf_filter_pid_drop_packet(ctx->ipid);
		return e;
	}
	/* a photograph: the time of a frame is the number of its tile */
	tile = (u32)gf_filter_pck_get_cts(pck);
	if (!ctx->sent && tile < ctx->cols * ctx->rows)
	{
		if (!ctx->planes)
			e = new_whole(ctx);
		if (!e && (ctx->whole.sub_x != ctx->in.sub_x || ctx->whole.sub_y != ctx->in.sub_y || ctx->whole.depth != ctx->in.depth))
			e = GF_NOT_SUPPORTED;
		if (!e)
		{
			yuv_put_tile(&ctx->whole, (tile % ctx->cols) * ctx->in.width, (tile / ctx->cols) * ctx->in.height, &ctx->in);
			if (++ctx->nb_done == ctx->cols * ctx->rows)
			{
				ctx->sent = GF_TRUE;
				e = send_rgb(ctx, &ctx->whole, NULL);
			}
		}
	}
	gf_filter_pid_drop_packet(ctx->ipid);
	return e;
}

static void yuvrgb_finalize(GF_Filter *filter)
{
	GF_YUVRGBCtx *ctx = (GF_YUVRGBCtx *)gf_filter_get_udta(filter);
	if (ctx->planes)
		gf_free(ctx->planes);
}

/* the output is RGB and nothing else: confirm it, refuse the rest */
static GF_Err yuvrgb_reconfigure_output(GF_Filter *filter, GF_FilterPid *pid)
{
	const GF_PropertyValue *p;
	GF_YUVRGBCtx *ctx = (GF_YUVRGBCtx *)gf_filter_get_udta(filter);

	if (ctx->opid != pid)
		return GF_BAD_PARAM;
	p = gf_filter_pid_caps_query(pid, GF_PROP_PID_PIXFMT);
	if (p && p->value.uint != GF_PIXEL_RGB)
		return GF_NOT_SUPPORTED;
	p = gf_filter_pid_caps_query(pid, GF_PROP_PID_CODECID);
	if (p && p->value.uint != GF_CODECID_RAW)
		return GF_NOT_SUPPORTED;
	return GF_OK;
}

#define FORMAT(_f, _dir)                                 \
	{                                                    \
		GF_PROP_PID_PIXFMT, {GF_PROP_UINT, {.uint = _f}}, NULL, \
			GF_CAPFLAG_IN_BUNDLE | _dir | GF_CAPFLAG_RECONFIG   \
	}

static const GF_FilterCapability YUVRGBCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_VISUAL),
		CAP_UINT(GF_CAPS_INPUT_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
		FORMAT(GF_PIXEL_YUV, GF_CAPFLAG_INPUT),
		FORMAT(GF_PIXEL_YUV_10, GF_CAPFLAG_INPUT),
		FORMAT(GF_PIXEL_YUV422, GF_CAPFLAG_INPUT),
		FORMAT(GF_PIXEL_YUV422_10, GF_CAPFLAG_INPUT),
		FORMAT(GF_PIXEL_YUV444, GF_CAPFLAG_INPUT),
		FORMAT(GF_PIXEL_YUV444_10, GF_CAPFLAG_INPUT),
		FORMAT(GF_PIXEL_RGB, GF_CAPFLAG_OUTPUT),
};

GF_FilterRegister YUVRGBRegister = {
	.name = "yuv2rgb",
	GF_FS_SET_DESCRIPTION("YUV to RGB converter")
		GF_FS_SET_HELP("This filter converts planar YUV pictures (4:2:0, 4:2:2, 4:4:4, 8 or 10 bits) to packed RGB, with the matrix and the range their source declares. For a photograph it also puts the tiles together, crops, rotates and mirrors. It lets a video decoder show a still picture.")
			.private_size = sizeof(GF_YUVRGBCtx),
	SETCAPS(YUVRGBCaps),
	.configure_pid = yuvrgb_configure_pid,
	.reconfigure_output = yuvrgb_reconfigure_output,
	.process = yuvrgb_process,
	.finalize = yuvrgb_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE yuv2rgb_register(GF_FilterSession *session)
{
	return &YUVRGBRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_yuv2rgb(void)
{
	gf_filter_auto_register("yuv2rgb", yuv2rgb_register);
}
