#include <string.h>
#include <turbojpeg.h>
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#include "video.h"
#include "protocol.h"

// --- JPEG ---
static tjhandle		g_tj = NULL;

// --- H.264 ---
static const AVCodec	*g_codec = NULL;
static AVCodecContext	*g_ctx = NULL;
static AVBufferRef	*g_hw_device = NULL;		// decodeur materiel de la Switch (NVDEC)
static enum AVPixelFormat g_hw_pix_fmt = AV_PIX_FMT_NONE;	// format des images restees dans la memoire video
static AVFrame		*g_frame = NULL;		// image decodee (memoire video si decodage materiel)
static AVFrame		*g_sw_frame = NULL;		// meme image recopiee en memoire normale
static AVPacket		*g_pkt = NULL;
static struct SwsContext *g_sws = NULL;			// conversion YUV -> RGBA
static bool		g_use_hw = false;
static int		g_hw_failures = 0;		// erreurs du decodeur materiel d'affilee

#define HW_MAX_FAILURES	30	// au-dela, on repasse au decodage logiciel

// FFmpeg propose plusieurs formats : on choisit celui du decodeur materiel s'il est la.
static enum AVPixelFormat pick_format(AVCodecContext *ctx, const enum AVPixelFormat *fmts)
{
	(void)ctx;
	for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++)
		if (*p == g_hw_pix_fmt)
			return *p;
	for (const enum AVPixelFormat *p = fmts; *p != AV_PIX_FMT_NONE; p++) {
		const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(*p);
		if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL))
			return *p;
	}
	return AV_PIX_FMT_NONE;
}

static void close_decoder(void)
{
	avcodec_free_context(&g_ctx);
	av_buffer_unref(&g_hw_device);
	g_hw_pix_fmt = AV_PIX_FMT_NONE;
	g_use_hw = false;
}

static bool open_decoder(bool try_hw)
{
	close_decoder();
	g_ctx = avcodec_alloc_context3(g_codec);
	if (!g_ctx)
		return false;
	g_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
	g_ctx->flags2 |= AV_CODEC_FLAG2_FAST;

	if (try_hw) {
		enum AVHWDeviceType type = av_hwdevice_find_type_by_name("nvtegra");
		if (type != AV_HWDEVICE_TYPE_NONE) {
			for (int i = 0;; i++) {
				const AVCodecHWConfig *cfg = avcodec_get_hw_config(g_codec, i);
				if (!cfg)
					break;
				if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && cfg->device_type == type) {
					g_hw_pix_fmt = cfg->pix_fmt;
					break;
				}
			}
			if (g_hw_pix_fmt != AV_PIX_FMT_NONE && av_hwdevice_ctx_create(&g_hw_device, type, NULL, NULL, 0) == 0) {
				g_ctx->hw_device_ctx = av_buffer_ref(g_hw_device);
				g_ctx->get_format = pick_format;
				g_use_hw = true;
			}
		}
	}
	if (!g_use_hw) {
		// Decodage logiciel : on repartit l'image sur 3 coeurs.
		g_ctx->thread_count = 3;
		g_ctx->thread_type = FF_THREAD_SLICE;
	}
	if (avcodec_open2(g_ctx, g_codec, NULL) < 0) {
		close_decoder();
		return false;
	}
	g_hw_failures = 0;
	return true;
}

bool video_init(void)
{
	g_tj = tjInitDecompress();
	g_codec = avcodec_find_decoder(AV_CODEC_ID_H264);
	g_frame = av_frame_alloc();
	g_sw_frame = av_frame_alloc();
	g_pkt = av_packet_alloc();
	if (!g_codec || !g_frame || !g_sw_frame || !g_pkt)
		return g_tj != NULL;
	if (!open_decoder(true))
		open_decoder(false);
	return g_tj != NULL;
}

void video_exit(void)
{
	close_decoder();
	sws_freeContext(g_sws);
	g_sws = NULL;
	av_frame_free(&g_frame);
	av_frame_free(&g_sw_frame);
	av_packet_free(&g_pkt);
	if (g_tj)
		tjDestroy(g_tj);
	g_tj = NULL;
}

const char *video_h264_backend(void)
{
	if (!g_ctx)
		return "indisponible";
	return g_use_hw ? "materiel (NVDEC)" : "logiciel";
}

void video_reset_h264(void)
{
	if (g_ctx)
		avcodec_flush_buffers(g_ctx);
}

bool video_decode_jpeg(const u8 *data, u32 size, u8 *out)
{
	if (!g_tj)
		return false;
	int w = 0, h = 0, subsamp = 0, colorspace = 0;
	if (tjDecompressHeader3(g_tj, data, size, &w, &h, &subsamp, &colorspace) != 0)
		return false;
	if (w <= 0 || h <= 0 || w > SCREEN_W || h > SCREEN_H)
		return false;
	if (w != SCREEN_W || h != SCREEN_H)
		memset(out, 0, SCREEN_W * SCREEN_H * 4);
	return tjDecompress2(g_tj, data, size, out, w, SCREEN_W * 4, h, TJPF_RGBA, TJFLAG_FASTDCT) == 0;
}

// Recopie une image du decodeur materiel en memoire normale.
// Adresse et largeur de ligne alignees sur 256 octets : la copie se fait alors par la puce VIC, bien plus vite.
static AVFrame *download_frame(AVFrame *hw)
{
	enum AVPixelFormat sw_format = AV_PIX_FMT_NV12;
	if (hw->hw_frames_ctx)
		sw_format = ((AVHWFramesContext *)hw->hw_frames_ctx->data)->sw_format;
	if (g_sw_frame->width != hw->width || g_sw_frame->height != hw->height || g_sw_frame->format != sw_format) {
		av_frame_unref(g_sw_frame);
		g_sw_frame->format = sw_format;
		g_sw_frame->width = hw->width;
		g_sw_frame->height = hw->height;
		if (av_frame_get_buffer(g_sw_frame, 256) < 0)
			return NULL;
	}
	if (av_hwframe_transfer_data(g_sw_frame, hw, 0) < 0)
		return NULL;
	return g_sw_frame;
}

static bool convert_to_rgba(const AVFrame *src, u8 *out)
{
	g_sws = sws_getCachedContext(g_sws, src->width, src->height, (enum AVPixelFormat)src->format,
		SCREEN_W, SCREEN_H, AV_PIX_FMT_RGBA, SWS_FAST_BILINEAR, NULL, NULL, NULL);
	if (!g_sws)
		return false;
	u8 *dst[4] = { out, NULL, NULL, NULL };
	int dst_linesize[4] = { SCREEN_W * 4, 0, 0, 0 };
	sws_scale(g_sws, (const u8 *const *)src->data, src->linesize, 0, src->height, dst, dst_linesize);
	return true;
}

int video_decode_h264(u8 *data, u32 size, u8 *out)
{
	if (!g_ctx)
		return -1;
	g_pkt->data = data;
	g_pkt->size = (int)size;
	int ret = avcodec_send_packet(g_ctx, g_pkt);
	g_pkt->data = NULL;
	g_pkt->size = 0;
	if (ret < 0 && ret != AVERROR(EAGAIN))
		goto failure;

	int got = 0;
	for (;;) {
		ret = avcodec_receive_frame(g_ctx, g_frame);
		if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
			break;
		if (ret < 0)
			goto failure;
		const AVFrame *src = g_frame;
		if (g_frame->format == g_hw_pix_fmt && g_hw_pix_fmt != AV_PIX_FMT_NONE) {
			src = download_frame(g_frame);
			if (!src) {
				av_frame_unref(g_frame);
				goto failure;
			}
		}
		if (convert_to_rgba(src, out))
			got = 1;
		av_frame_unref(g_frame);
	}
	if (got)
		g_hw_failures = 0;
	return got;

failure:
	// Trop d'erreurs avec le decodeur materiel : on bascule en logiciel.
	if (g_use_hw && ++g_hw_failures >= HW_MAX_FAILURES)
		open_decoder(false);
	return -1;
}
