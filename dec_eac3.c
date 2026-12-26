/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / E-AC-3 decoder filter.
 *
 *  E-AC-3 (Dolby Digital Plus, ETSI TS 102 366 annex E) is decoded by the
 *  libavcodec of FFmpeg, built with this decoder only. liba52, which reads
 *  AC-3, does not know this second syntax.
 *
 *  What this file adds is the cutting of the stream. A sound of more than 5.1
 *  channels is several frames: an independent one, that an AC-3 frame may
 *  replace on discs, and dependent ones that add or replace channels.
 *  libavcodec wants them together. Other independent frames, numbered 1 and
 *  up, are other programmes: they are left out. The filter does so itself,
 *  whatever the source: a raw file, the packets of a transport stream, that
 *  start anywhere, or the samples of an MP4, that may hold several frames of
 *  less than six blocks.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>
#include <math.h>

#include <libavcodec/avcodec.h>
#include <libavcodec/ac3_parser.h>
#include <libavutil/opt.h>

/* a frame is 4096 bytes at most, and a programme has at most 8 dependent ones */
#define MAX_FRAME 4096
#define MAX_UNIT (9 * MAX_FRAME)
#define MAX_MARKS 64

typedef struct
{
	u32 pos;
	u64 cts;
} Mark;

typedef struct
{
	GF_FilterPid *ipid, *opid;
	Bool drc;
	AVCodecContext *dec;
	AVFrame *frame;
	AVPacket *pkt;

	/* what was received and not decoded yet */
	u8 *buf;
	u32 size, alloc;
	/* the times of the input packets, by their place in buf */
	Mark marks[MAX_MARKS];
	u32 nb_marks;
	Bool framed;

	/* time of the next output packet: base, plus samples since */
	u64 base, samples;
	u32 timescale;
	u32 srate, channels;
	u64 mask;
	Bool lost;
} GF_EAC3Dec;

typedef struct
{
	u32 size;
	Bool dependent;
	u32 id;
} Head;

/* reads the head of a frame, 0 if this is not one */
static Bool read_head(const u8 *d, u32 size, Head *h)
{
	uint8_t bsid;
	uint16_t bytes;
	u8 tmp[16 + AV_INPUT_BUFFER_PADDING_SIZE];

	if ((size < 16) || (d[0] != 0x0B) || (d[1] != 0x77))
		return GF_FALSE;
	memset(tmp, 0, sizeof(tmp));
	memcpy(tmp, d, 16);
	if (av_ac3_parse_header(tmp, 16, &bsid, &bytes) < 0)
		return GF_FALSE;
	if (bytes < 16)
		return GF_FALSE;
	h->size = bytes;
	h->dependent = GF_FALSE;
	h->id = 0;
	if (bsid > 10)
	{
		h->dependent = ((d[2] >> 6) == 1) ? GF_TRUE : GF_FALSE;
		h->id = (d[2] >> 3) & 7;
	}
	return GF_TRUE;
}

static u64 gpac_layout(const AVChannelLayout *l)
{
	static const struct { u64 av, gf; } map[] = {
		{AV_CH_FRONT_LEFT, GF_AUDIO_CH_FRONT_LEFT},
		{AV_CH_FRONT_RIGHT, GF_AUDIO_CH_FRONT_RIGHT},
		{AV_CH_FRONT_CENTER, GF_AUDIO_CH_FRONT_CENTER},
		{AV_CH_LOW_FREQUENCY, GF_AUDIO_CH_LFE},
		{AV_CH_SIDE_LEFT, GF_AUDIO_CH_SURROUND_LEFT},
		{AV_CH_SIDE_RIGHT, GF_AUDIO_CH_SURROUND_RIGHT},
		{AV_CH_BACK_LEFT, GF_AUDIO_CH_REAR_SURROUND_LEFT},
		{AV_CH_BACK_RIGHT, GF_AUDIO_CH_REAR_SURROUND_RIGHT},
		{AV_CH_BACK_CENTER, GF_AUDIO_CH_REAR_CENTER},
		{AV_CH_FRONT_LEFT_OF_CENTER, GF_AUDIO_CH_FRONT_CENTER_LEFT},
		{AV_CH_FRONT_RIGHT_OF_CENTER, GF_AUDIO_CH_FRONT_CENTER_RIGHT},
		{AV_CH_SURROUND_DIRECT_LEFT, GF_AUDIO_CH_SURROUND_DIRECT_LEFT},
		{AV_CH_SURROUND_DIRECT_RIGHT, GF_AUDIO_CH_SURROUND_DIRECT_RIGHT},
		{AV_CH_WIDE_LEFT, GF_AUDIO_CH_WIDE_FRONT_LEFT},
		{AV_CH_WIDE_RIGHT, GF_AUDIO_CH_WIDE_FRONT_RIGHT},
		{AV_CH_TOP_FRONT_LEFT, GF_AUDIO_CH_FRONT_TOP_LEFT},
		{AV_CH_TOP_FRONT_RIGHT, GF_AUDIO_CH_FRONT_TOP_RIGHT},
		{AV_CH_TOP_FRONT_CENTER, GF_AUDIO_CH_FRONT_TOP_CENTER},
		{AV_CH_TOP_CENTER, GF_AUDIO_CH_CENTER_SURROUND_TOP},
		{AV_CH_LOW_FREQUENCY_2, GF_AUDIO_CH_LFE2},
	};
	u32 i;
	u64 out = 0;
	for (i = 0; i < GF_ARRAY_LENGTH(map); i++)
		if (l->u.mask & map[i].av)
			out |= map[i].gf;
	return out;
}

static GF_Err open_decoder(GF_EAC3Dec *ctx)
{
	const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_EAC3);
	if (ctx->dec)
		avcodec_free_context(&ctx->dec);
	if (!codec)
		return GF_NOT_SUPPORTED;
	ctx->dec = avcodec_alloc_context3(codec);
	if (!ctx->dec)
		return GF_OUT_OF_MEM;
	ctx->dec->thread_count = 1;
	av_opt_set_double(ctx->dec, "drc_scale", ctx->drc ? 1.0 : 0.0, AV_OPT_SEARCH_CHILDREN);
	return (avcodec_open2(ctx->dec, codec, NULL) < 0) ? GF_NOT_SUPPORTED : GF_OK;
}

static GF_Err eac3dec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	u32 srate = 48000, channels = 2;
	GF_Err e;
	GF_EAC3Dec *ctx = (GF_EAC3Dec *)gf_filter_get_udta(filter);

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

	if (!ctx->dec)
	{
		e = open_decoder(ctx);
		if (e)
			return e;
	}
	ctx->ipid = pid;

	/* the packets hold whole frames, unless the source is a file or says so */
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_STREAM_TYPE);
	ctx->framed = (p && (p->value.uint == GF_STREAM_AUDIO)) ? GF_TRUE : GF_FALSE;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_UNFRAMED);
	if (p && p->value.boolean)
		ctx->framed = GF_FALSE;
	if (ctx->framed)
		gf_filter_pid_set_framing_mode(pid, GF_TRUE);

	p = gf_filter_pid_get_property(pid, GF_PROP_PID_SAMPLE_RATE);
	if (p && p->value.uint)
		srate = p->value.uint;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_NUM_CHANNELS);
	if (p && p->value.uint)
		channels = p->value.uint;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_TIMESCALE);
	ctx->timescale = (p && p->value.uint) ? p->value.uint : 0;

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);
	gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_UNFRAMED, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DECODER_CONFIG, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_STREAM_TYPE, &PROP_UINT(GF_STREAM_AUDIO));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_FORMAT, &PROP_UINT(GF_AUDIO_FMT_S16));
	/* a guess until the first frame is decoded; after a change of the input,
	 * what the last frame said */
	if (ctx->srate)
	{
		srate = ctx->srate;
		channels = ctx->channels;
	}
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(srate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(channels));
	if (!ctx->timescale)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(srate));
	if (ctx->mask)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(ctx->mask));
	else if (channels <= 2)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT((channels == 1) ? GF_AUDIO_CH_FRONT_CENTER : (GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT)));
	return GF_OK;
}

static u64 to_timescale(GF_EAC3Dec *ctx, u64 samples)
{
	if (!ctx->timescale || !ctx->srate)
		return samples;
	return gf_timestamp_rescale(samples, ctx->srate, ctx->timescale);
}

static GF_Err send_frame(GF_EAC3Dec *ctx)
{
	GF_FilterPacket *pck;
	u8 *data;
	s16 *out;
	u64 cts;
	u32 i, c, n = (u32)ctx->frame->nb_samples, nch = (u32)ctx->frame->ch_layout.nb_channels;
	u64 mask = gpac_layout(&ctx->frame->ch_layout);

	if (!n || !nch || (ctx->frame->format != AV_SAMPLE_FMT_FLTP) || (ctx->frame->sample_rate <= 0))
		return GF_NON_COMPLIANT_BITSTREAM;

	if ((ctx->srate != (u32)ctx->frame->sample_rate) || (ctx->channels != nch) || (ctx->mask != mask))
	{
		/* the clock counts samples of the former rate */
		if (ctx->srate && (ctx->srate != (u32)ctx->frame->sample_rate))
		{
			ctx->base += to_timescale(ctx, ctx->samples);
			ctx->samples = 0;
		}
		ctx->srate = (u32)ctx->frame->sample_rate;
		ctx->channels = nch;
		ctx->mask = mask;
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(ctx->srate));
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(nch));
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(mask));
		if (!ctx->timescale)
			gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(ctx->srate));
	}

	pck = gf_filter_pck_new_alloc(ctx->opid, n * nch * 2, &data);
	if (!pck)
		return GF_OUT_OF_MEM;
	out = (s16 *)data;
	for (c = 0; c < nch; c++)
	{
		const float *in = (const float *)ctx->frame->extended_data[c];
		for (i = 0; i < n; i++)
		{
			float v = in[i] * 32768.0f;
			/* written so that a NaN gives silence */
			out[i * nch + c] = (v >= 32767.0f) ? 32767 : (v <= -32768.0f) ? -32768 : (v == v) ? (s16)lrintf(v) : 0;
		}
	}
	cts = ctx->base + to_timescale(ctx, ctx->samples);
	ctx->samples += n;
	gf_filter_pck_set_cts(pck, cts);
	gf_filter_pck_set_dts(pck, cts);
	gf_filter_pck_set_duration(pck, (u32)(ctx->base + to_timescale(ctx, ctx->samples) - cts));
	gf_filter_pck_set_sap(pck, GF_FILTER_SAP_1);
	return gf_filter_pck_send(pck);
}

/* decodes one independent frame and its dependent ones */
static void decode_unit(GF_EAC3Dec *ctx, u32 pos, u32 size)
{
	u32 i, last = 0;

	/* the time of a packet is that of the first frame that starts in it */
	for (i = 0; i < ctx->nb_marks; i++)
		if (ctx->marks[i].pos <= pos)
			last = i + 1;
	if (last)
	{
		if (ctx->marks[last - 1].cts != GF_FILTER_NO_TS)
		{
			ctx->base = ctx->marks[last - 1].cts;
			ctx->samples = 0;
		}
		ctx->nb_marks -= last;
		memmove(ctx->marks, ctx->marks + last, ctx->nb_marks * sizeof(Mark));
	}

	av_packet_unref(ctx->pkt);
	if (av_new_packet(ctx->pkt, (int)size) < 0)
		return;
	memcpy(ctx->pkt->data, ctx->buf + pos, size);
	if (avcodec_send_packet(ctx->dec, ctx->pkt) >= 0)
	{
		while (avcodec_receive_frame(ctx->dec, ctx->frame) >= 0)
		{
			send_frame(ctx);
			av_frame_unref(ctx->frame);
		}
	}
	else
		GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[EAC3Dec] a frame could not be decoded\n"));
	av_packet_unref(ctx->pkt);
}

/* Decodes the units that are whole in the buffer. The last one is known to be
 * whole when the frame after it is an independent one, or when nothing else
 * comes: the end of the stream, or of a packet that holds whole frames. */
static void decode_buffer(GF_EAC3Dec *ctx, Bool last)
{
	u32 pos = 0, i;

	while (pos + 16 <= ctx->size)
	{
		Head h, next;
		u32 start = pos, end;
		/* the programme that the frame at end belongs to is the first one */
		Bool ours = GF_TRUE, whole = last, cut = GF_FALSE;

		if (!read_head(ctx->buf + pos, ctx->size - pos, &h))
		{
			if (!ctx->lost)
				GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[EAC3Dec] lost the frames, looking for the next one\n"));
			ctx->lost = GF_TRUE;
			pos++;
			continue;
		}
		if (pos + h.size > ctx->size)
		{
			if (!last)
				break;
			pos++;
			continue;
		}
		/* after a loss, two bytes are not enough to trust a frame */
		if (ctx->lost && (pos + h.size + 16 <= ctx->size) && !read_head(ctx->buf + pos + h.size, ctx->size - pos - h.size, &next))
		{
			pos++;
			continue;
		}
		ctx->lost = GF_FALSE;
		if (h.dependent || h.id)
		{
			pos += h.size;
			continue;
		}

		end = pos + h.size;
		while (end + 16 <= ctx->size)
		{
			if (!read_head(ctx->buf + end, ctx->size - end, &next))
			{
				whole = GF_TRUE;
				break;
			}
			if (!next.dependent && !next.id)
			{
				whole = GF_TRUE;
				break;
			}
			if (end + next.size > ctx->size)
				break;
			if (!next.dependent)
				ours = GF_FALSE;
			if (ours && !cut && (end + next.size - start <= MAX_UNIT))
				end += next.size;
			else
			{
				/* another programme: what is ours stops here */
				if (!cut)
				{
					cut = GF_TRUE;
					whole = GF_TRUE;
				}
				break;
			}
		}
		if (!whole)
			break;
		decode_unit(ctx, start, end - start);
		pos = end;
	}
	if (last)
		pos = ctx->size;

	if (pos)
	{
		ctx->size -= pos;
		memmove(ctx->buf, ctx->buf + pos, ctx->size);
		for (i = 0; i < ctx->nb_marks; i++)
			ctx->marks[i].pos = (ctx->marks[i].pos > pos) ? (ctx->marks[i].pos - pos) : 0;
	}
}

static GF_Err eac3dec_process(GF_Filter *filter)
{
	const u8 *data;
	u32 size;
	u64 cts;
	GF_FilterPacket *pck;
	GF_EAC3Dec *ctx = (GF_EAC3Dec *)gf_filter_get_udta(filter);

	if (!ctx->ipid || !ctx->opid)
		return GF_OK;
	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			decode_buffer(ctx, GF_TRUE);
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = gf_filter_pck_get_data(pck, &size);
	if (!data || !size)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OK;
	}

	if (ctx->size + size > ctx->alloc)
	{
		u32 alloc = ctx->size + size + MAX_UNIT;
		u8 *b = (u8 *)gf_realloc(ctx->buf, alloc);
		if (!b)
		{
			gf_filter_pid_drop_packet(ctx->ipid);
			return GF_OUT_OF_MEM;
		}
		ctx->buf = b;
		ctx->alloc = alloc;
	}
	/* a file has no time but its first byte */
	cts = ctx->timescale ? gf_filter_pck_get_cts(pck) : GF_FILTER_NO_TS;
	if (cts != GF_FILTER_NO_TS)
	{
		if (ctx->nb_marks == MAX_MARKS)
		{
			ctx->nb_marks--;
			memmove(ctx->marks, ctx->marks + 1, ctx->nb_marks * sizeof(Mark));
		}
		ctx->marks[ctx->nb_marks].pos = ctx->size;
		ctx->marks[ctx->nb_marks].cts = cts;
		ctx->nb_marks++;
	}
	memcpy(ctx->buf + ctx->size, data, size);
	ctx->size += size;
	gf_filter_pid_drop_packet(ctx->ipid);

	decode_buffer(ctx, ctx->framed);
	return GF_OK;
}

static Bool eac3dec_process_event(GF_Filter *filter, const GF_FilterEvent *evt)
{
	GF_EAC3Dec *ctx = (GF_EAC3Dec *)gf_filter_get_udta(filter);
	/* Before a seek: nothing of what was received holds any more. Not on
	 * PLAY, that comes after the first packet when the session starts. */
	if (evt->base.type == GF_FEVT_STOP)
	{
		ctx->size = 0;
		ctx->nb_marks = 0;
		ctx->base = ctx->samples = 0;
		ctx->lost = GF_FALSE;
		if (ctx->dec)
			avcodec_flush_buffers(ctx->dec);
	}
	return GF_FALSE;
}

static GF_Err eac3dec_initialize(GF_Filter *filter)
{
	GF_EAC3Dec *ctx = (GF_EAC3Dec *)gf_filter_get_udta(filter);
	ctx->frame = av_frame_alloc();
	ctx->pkt = av_packet_alloc();
	return (ctx->frame && ctx->pkt) ? GF_OK : GF_OUT_OF_MEM;
}

static void eac3dec_finalize(GF_Filter *filter)
{
	GF_EAC3Dec *ctx = (GF_EAC3Dec *)gf_filter_get_udta(filter);
	if (ctx->frame)
		av_frame_free(&ctx->frame);
	if (ctx->pkt)
		av_packet_free(&ctx->pkt);
	if (ctx->dec)
		avcodec_free_context(&ctx->dec);
	if (ctx->buf)
		gf_free(ctx->buf);
}

static const GF_FilterCapability EAC3DecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_FILE),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_FILE_EXT, "eac3|ec3"),
		CAP_STRING(GF_CAPS_INPUT, GF_PROP_PID_MIME, "audio/eac3|audio/x-eac3"),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
		{0},
		CAP_UINT(GF_CAPS_INPUT_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_CODECID_EAC3),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

#define OFFS(_n) #_n, offsetof(GF_EAC3Dec, _n)
static const GF_FilterArgs EAC3DecArgs[] =
	{
		{OFFS(drc), "apply the range control of the stream, as a decoder does by default; without it the sound has the levels it was mixed at", GF_PROP_BOOL, "true", NULL, 0},
		{0}};

GF_FilterRegister EAC3DecRegister = {
	.name = "eac3dec",
	GF_FS_SET_DESCRIPTION("E-AC-3 decoder")
		GF_FS_SET_HELP("This filter decodes E-AC-3 (Dolby Digital Plus), raw or from a demultiplexer, up to 7.1 channels, using a reduced FFmpeg build carrying this decoder only. The objects of Dolby Atmos are ignored: the channels they are carried in are played.")
			.private_size = sizeof(GF_EAC3Dec),
	.args = EAC3DecArgs,
	SETCAPS(EAC3DecCaps),
	.initialize = eac3dec_initialize,
	.configure_pid = eac3dec_configure_pid,
	.process = eac3dec_process,
	.process_event = eac3dec_process_event,
	.finalize = eac3dec_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE eac3dec_register(GF_FilterSession *session)
{
	return &EAC3DecRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_eac3dec(void)
{
	gf_filter_auto_register("eac3dec", eac3dec_register);
}
