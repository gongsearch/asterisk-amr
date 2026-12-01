/*** MODULEINFO
	 <depend>amr_nb</depend>
	 <depend>amr_wb_decoder</depend>
	 <depend>amr_wb_encoder</depend>
***/

#include "asterisk.h"

/* version 1.0 */
/* based on codecs/codec_opus.c */

#include "asterisk/codec.h"             /* for AST_MEDIA_TYPE_AUDIO */
#include "asterisk/format.h"            /* for ast_format_get_attribute_data */
#include "asterisk/frame.h"             /* for ast_frame, etc */
#include "asterisk/linkedlists.h"       /* for AST_LIST_NEXT, etc */
#include "asterisk/logger.h"            /* for ast_log, ast_debug, etc */
#include "asterisk/module.h"
#include "asterisk/translate.h"         /* for ast_trans_pvt, etc */
#include "asterisk/channel.h"           /* for ast_channel_writetrans, iterators */
#include "asterisk/cli.h"               /* for ast_cli_entry (amr show) */
#include "asterisk/lock.h"              /* for ast_mutex_t, ast_cond_t */
#include "asterisk/rtp_engine.h"        /* for ast_rtp_instance_get_stats */
#include "asterisk/utils.h"             /* for ast_pthread_create_background */

#include <opencore-amrnb/interf_dec.h>
#include <opencore-amrnb/interf_enc.h>
#include <opencore-amrwb/dec_if.h>
#include <vo-amrwbenc/enc_if.h>

#include "asterisk/amr.h"

#define BUFFER_SAMPLES 16000 /* 1000 milliseconds */

/* Sample frame data */
#include "asterisk/slin.h"
#include "ex_amr.h"

/* 2026-11-29: decoder handles multi-frame packets, redundancy (max-red), malformed packets and packet loss */
#define AMR_MAX_CONCEAL 5 /* lost frames (100 ms) we conceal at most per gap */

/* 2026-12-01: statistics since the module was loaded, for "amr show" (like "opus show") */
static struct amr_usage {
	int decoders;            /* decoders in use (encoders: tune_encoders) */
	int lost_concealed;      /* lost frames concealed (sequence gaps) */
	int marked_lost;         /* frames the packet marked lost (SPEECH_LOST, Q=0, failed CRC), concealed */
	int redundant;           /* redundant copies of frames already decoded, skipped */
	int jb_frames;           /* empty frames of a jitter buffer: comfort noise or concealment */
	int malformed;           /* malformed RTP payloads (treated as lost) */
	int peer_requests;       /* mode changes the peer requested (CMR) for our encoder */
	int cmr_low;             /* our CMR asked the peer for a lower mode (we see loss) */
	int implausible;         /* loss windows ignored as implausible (sequence jump) */
} usage;

struct amr_coder_pvt {
	void *state; /* May be encoder or decoder */
	unsigned int frames;
	int enc_mode; /* 2026-11-30: encoder: mode in use (-1: not yet), see amr_next_mode() */
	/* 2026-11-30: encoder: our change-mode request to the peer (15 = none), see amr_tune_channel() */
	unsigned int cmr_req;
	int cmr_low;                /* we asked for a lower mode because of loss */
	int cmr_release;            /* frames that still ask for the highest mode, then 15 */
	int have_stats;
	unsigned int rx_count, rx_ploss;
	double rx_loss;             /* percent, smoothed */
	/* decoder only: loss/redundancy tracking */
	int have_seq;
	unsigned short last_seq;
	int last_nframes;
	int have_ts;
	long next_ts; /* ms, timestamp of the next frame we expect */
	unsigned int bad_packets;
	int plc_frames; /* frames concealed for empty (interpolated) frames since the last packet */
	int have_last;
	unsigned char last_frame[1 + 61]; /* last good frame (storage format), repeated for short losses */
	int16_t buf[BUFFER_SAMPLES];
};

static int tune_encoders; /* 2026-11-30: encoders in use (only then the tuner looks at the channels) */

static int lintoamr_new(struct ast_trans_pvt *pvt)
{
	struct amr_coder_pvt *apvt = pvt->pvt;
	const unsigned int sample_rate = pvt->t->src_codec.sample_rate;

	struct amr_attr *attr = pvt->explicit_dst ? ast_format_get_attribute_data(pvt->explicit_dst) : NULL;
	const int dtx = attr ? attr->vad : 0;

	if (8000 == sample_rate) {
		apvt->state = Encoder_Interface_init(dtx);
	} else if (16000 == sample_rate) {
		apvt->state = E_IF_init();
	}

	if (!apvt->state) {
		ast_log(LOG_ERROR, "Error creating the AMR encoder for %d\n", sample_rate);
		return -1;
	}

	apvt->frames = 0;
	apvt->enc_mode = -1;
	apvt->cmr_req = 15;
	ast_atomic_fetchadd_int(&tune_encoders, +1);
	ast_debug(3, "Created encoder (%d -> AMR) %p (Format %p)\n", sample_rate, apvt, pvt->explicit_dst);

	return 0;
}

static int amrtolin_new(struct ast_trans_pvt *pvt)
{
	struct amr_coder_pvt *apvt = pvt->pvt;
	const unsigned int sample_rate = pvt->t->dst_codec.sample_rate;

	if (8000 == sample_rate) {
		apvt->state = Decoder_Interface_init();
	} else if (16000 == sample_rate) {
		apvt->state = D_IF_init();
	}

	if (!apvt->state) {
		ast_log(LOG_ERROR, "Error creating the AMR decoder for %d\n", sample_rate);
		return -1;
	}

	apvt->frames = 0;
	apvt->have_seq = 0;
	apvt->last_nframes = 1;
	apvt->have_ts = 0;
	apvt->bad_packets = 0;
	apvt->have_last = 0;
	ast_debug(3, "Created decoder (AMR -> %d) %p\n", sample_rate, apvt);
	ast_atomic_fetchadd_int(&usage.decoders, +1);

	return 0;
}

static int lintoamr_framein(struct ast_trans_pvt *pvt, struct ast_frame *f)
{
	struct amr_coder_pvt *apvt = pvt->pvt;

	/* XXX We should look at how old the rest of our stream is, and if it
	   is too old, then we should overwrite it entirely, otherwise we can
	   get artifacts of earlier talk that do not belong */
	memcpy(apvt->buf + pvt->samples, f->data.ptr, f->datalen);
	pvt->samples += f->samples;

	return 0;
}

/*
 * 2026-11-30: the mode for the next frame (RFC 4867 8.1). The target - start mode or the peer's CMR - is
 * limited to the negotiated mode-set (a CMR outside it: the next lower mode of the set, else its
 * lowest); a change happens only at every mode-change-period-th frame, and with mode-change-neighbor=1
 * only to the neighbouring mode of the set.
 */
static int amr_next_mode(struct amr_coder_pvt *apvt, const struct amr_attr *attr, int wideband)
{
	const int max = wideband ? 8 : 7;
	const unsigned int set = attr && attr->mode_set ? attr->mode_set : (1u << (max + 1)) - 1;
	int target = attr ? attr->mode_current : max, m;

	if (target < 0 || target > max) {
		target = max;
	}
	if (!(set & (1u << target))) {
		for (m = target; m >= 0 && !(set & (1u << m)); m--) {
		}
		if (m < 0) {
			for (m = 0; m <= max && !(set & (1u << m)); m++) {
			}
		}
		target = m <= max ? m : max;
	}
	if (apvt->enc_mode < 0) {
		apvt->enc_mode = target; /* the start mode is not a change */
	} else if (target != apvt->enc_mode
		&& (!attr || attr->mode_change_period <= 1 || apvt->frames % attr->mode_change_period == 0)) {
		if (attr && attr->mode_change_neighbor) {
			const int dir = target > apvt->enc_mode ? 1 : -1;

			for (m = apvt->enc_mode + dir; m >= 0 && m <= max && !(set & (1u << m)); m += dir) {
			}
			if (m >= 0 && m <= max) {
				apvt->enc_mode = m;
			}
		} else {
			apvt->enc_mode = target;
		}
	}
	apvt->frames++;
	return apvt->enc_mode;
}

static struct ast_frame *lintoamr_frameout(struct ast_trans_pvt *pvt)
{
	struct amr_coder_pvt *apvt = pvt->pvt;
	const unsigned int sample_rate = pvt->t->src_codec.sample_rate;
	const unsigned int frame_size = sample_rate / 50;
	struct ast_frame *result = NULL;
	struct ast_frame *last = NULL;
	int samples = 0; /* output samples */

	struct amr_attr *attr = ast_format_get_attribute_data(pvt->f.subclass.format);
	const int dtx = attr ? attr->vad : 0;
	const int aligned = 0; /* 2026-11-29: canonical form inside Asterisk, see include/asterisk/amr.h */

	while (pvt->samples >= frame_size) {
		const int mode = amr_next_mode(apvt, attr, 16000 == sample_rate);
		struct ast_frame *current;
		const int force_speech = 0; /* ignored by underlying API anyway */
		const short *speech = apvt->buf + samples;
		unsigned char *out = pvt->outbuf.uc + 1;
		int status = -1; /* result value; either error or output bytes */

		if (8000 == sample_rate) {
			status = Encoder_Interface_Encode(apvt->state, mode, speech, out, force_speech);
		} else if (16000 == sample_rate) {
			status = E_IF_encode(apvt->state, mode, speech, out, dtx);
		}

		samples += frame_size;
		pvt->samples -= frame_size;

		if (status <= 0) {
			ast_log(LOG_ERROR, "Error encoding the AMR frame\n");
			current = NULL;
		} else if (((out[0] >> 3) & 0x0f) == 15) { /* NO_DATA (FT=15) */
			current = NULL; /* in case of silence do DTX */
		} else if (aligned) {
			pvt->outbuf.uc[0] = (apvt->cmr_req << 4); /* Change-Mode Request (CMR) */
			/* add one byte, because we added the CMR byte */
			current = ast_trans_frameout(pvt, status + 1, frame_size);
		} else {
			const int another = ((out[0] >> 7) & 0x01);
			const int type    = ((out[0] >> 3) & 0x0f);
			const int quality = ((out[0] >> 2) & 0x01);
			unsigned int i;

			/* to shift in place, clear bits beyond end and at start */
			out[0] = 0;
			out[status] = 0;
			/* shift in place, 6 bits */
			for (i = 0; i < status; i++) {
				out[i] = ((out[i] << 6) | (out[i + 1] >> 2));
			}
			/* restore first two bytes: [ CMR |F| FT |Q] */
			out[0] |= ((type << 7) | (quality << 6));
			pvt->outbuf.uc[0] = ((apvt->cmr_req << 4) | (another << 3) | (type >> 1)); /* CMR, see amr_tune_channel() */
			if (apvt->cmr_release && --apvt->cmr_release == 0) {
				apvt->cmr_req = 15; /* the peer had time to go back up */
			}

			if (8000 == sample_rate) {
				/* https://tools.ietf.org/html/rfc4867#section-3.6 */
				const int octets[16] = { 14, 15, 16, 18, 20, 22, 27, 32, 7 };

				status = octets[type];
			} else if (16000 == sample_rate) {
				/* 3GPP TS 26.201, Table A.1b, plus CMR (4 bits) and F (1 bit) / 8 */
				const int octets[16] = { 18, 24, 33, 37, 41, 47, 51, 59, 61, 7 };

				status = octets[type];
			}

			current = ast_trans_frameout(pvt, status, frame_size);
		}

		if (!current) {
			continue;
		} else if (last) {
			AST_LIST_NEXT(last, frame_list) = current;
		} else {
			result = current;
		}
		last = current;
	}

	/* Move the data at the end of the buffer to the front */
	if (samples) {
		memmove(apvt->buf, apvt->buf + samples, pvt->samples * 2);
	}

	return result;
}

static void amr_decode_one(struct ast_trans_pvt *pvt, const unsigned char *storage)
{
	struct amr_coder_pvt *apvt = pvt->pvt;
	const unsigned int sample_rate = pvt->t->dst_codec.sample_rate;
	const unsigned int frame_size = sample_rate / 50;
	const int bad_frame = 0; /* ignored by underlying API anyway */

	if (8000 == sample_rate) {
		Decoder_Interface_Decode(apvt->state, storage, pvt->outbuf.i16 + pvt->samples, bad_frame);
	} else {
		D_IF_decode(apvt->state, storage, pvt->outbuf.i16 + pvt->samples, bad_frame);
	}
	pvt->samples += frame_size;
	pvt->datalen += frame_size * 2;
}

static void amr_conceal_one(struct ast_trans_pvt *pvt, int run)
{
	struct amr_coder_pvt *apvt = pvt->pvt;
	const int wideband = (16000 == pvt->t->dst_codec.sample_rate);
	unsigned char storage[1 + 61];

	if (apvt->have_last && run < 2) {
		memcpy(storage, apvt->last_frame, sizeof(storage));
	} else {
		storage[0] = (wideband ? AMR_FT_SPEECH_LOST : AMR_FT_NO_DATA) << 3;
	}
	amr_decode_one(pvt, storage);
}

static int amrtolin_framein(struct ast_trans_pvt *pvt, struct ast_frame *f)
{
	struct amr_coder_pvt *apvt = pvt->pvt;
	const unsigned int sample_rate = pvt->t->dst_codec.sample_rate;
	const unsigned int frame_size = sample_rate / 50;
	const int wideband = (16000 == sample_rate);
	struct amr_attr *attr = ast_format_get_attribute_data(f->subclass.format);
	const struct amr_cfg canonical = { 0, };
	const int has_ts = ast_test_flag(f, AST_FRFLAG_HAS_TIMING_INFO);
	struct amr_frame fr[AMR_MAX_FRAMES];
	unsigned char storage[1 + 61];
	unsigned int cmr = 15, ill, ilp;
	int n, i, lost = 0, run = 0;

	if (!f->datalen || !f->data.ptr) {
		/* 2026-11-29: native PLC - an interpolated frame of the jitter buffer (JITTERBUFFER()) */
		if (pvt->samples + frame_size <= pvt->t->buffer_samples) {
			amr_conceal_one(pvt, apvt->plc_frames++);
			ast_atomic_fetchadd_int(&usage.jb_frames, 1);
			if (apvt->have_ts) {
				apvt->next_ts += 20;
			}
		}
		return 0;
	}

	/* the payload is in the canonical form (res_rtp_asterisk converts the call leg's packing) */
	n = amr_unpack(f->data.ptr, f->datalen, wideband, &canonical, &cmr, &ill, &ilp, fr, AMR_MAX_FRAMES);
	if (n < 0) {
		ast_atomic_fetchadd_int(&usage.malformed, 1);
		if (apvt->bad_packets++ % 500 == 0) {
			ast_log(LOG_WARNING, "malformed %s RTP payload (%d bytes, %s), treated as lost (%u so far)\n",
				wideband ? "AMR-WB" : "AMR", f->datalen, "canonical", apvt->bad_packets);
		}
	} else if (attr && cmr <= (wideband ? 8 : 7)) {
		if (attr->mode_current != cmr) {
			ast_atomic_fetchadd_int(&usage.peer_requests, 1);
		}
		attr->mode_current = cmr; /* change-mode request for our encoder */
	}

	/*
	 * packet loss and reordering, from the RTP sequence number; only for frames from RTP
	 * (the sample frames of the translator cost calculation all carry seqno 0)
	 */
	if (has_ts && apvt->have_seq) {
		const short d = (short) ((unsigned short) f->seqno - apvt->last_seq);

		if (d <= 0 && d > -100) {
			return 0; /* duplicate or late packet: its time has passed */
		}
		if (d > 1 && d <= 1 + AMR_MAX_CONCEAL) {
			lost = (d - 1) * apvt->last_nframes;
		}
	}
	if (has_ts) {
		apvt->have_seq = 1;
		apvt->last_seq = f->seqno;
	}
	if (n < 0) {
		lost += apvt->last_nframes;
	}
	lost = lost > apvt->plc_frames ? lost - apvt->plc_frames : 0;
	apvt->plc_frames = 0;

	if (n > 0 && has_ts && apvt->have_ts) {
		const long gap = (f->ts - apvt->next_ts) / 20;

		if (gap < -(AMR_MAX_FRAMES + 5) || gap > 3000) {
			apvt->have_ts = 0; /* timestamp jump (new stream): resync */
		} else if (lost > gap) {
			lost = gap > 0 ? gap : 0; /* redundant copies of the lost frames are in this packet */
		}
	}
	if (lost > AMR_MAX_CONCEAL) {
		lost = AMR_MAX_CONCEAL;
	}

	/*
	 * conceal lost frames: repeat the last good frame for up to 40 ms, then let the decoder
	 * mute. The concealment of OpenCORE itself attenuates the following good frames for a long
	 * time (measured with a 1 kHz tone: -0.7 dB at 2 % loss, -8 dB at 14 % loss).
	 * Frames marked lost inside a packet (SPEECH_LOST, NO_DATA with Q=0 from de-interleaving,
	 * and frames with Q=0, e.g. a failed frame CRC) are concealed the same way.
	 */
	for (i = 0; i < lost; i++) {
		if (pvt->samples + frame_size > pvt->t->buffer_samples) {
			break;
		}
		amr_conceal_one(pvt, run++);
		ast_atomic_fetchadd_int(&usage.lost_concealed, 1);
		if (apvt->have_ts) {
			apvt->next_ts += 20;
		}
	}

	for (i = 0; i < n; i++) {
		const long ts = f->ts + 20 * i;
		const int is_lost = fr[i].ft == AMR_FT_SPEECH_LOST || !fr[i].q;

		if (has_ts && apvt->have_ts && ts < apvt->next_ts - 10) {
			ast_atomic_fetchadd_int(&usage.redundant, 1);
			continue; /* redundant copy of a frame we already decoded */
		}
		if (pvt->samples + frame_size > pvt->t->buffer_samples) {
			ast_log(LOG_WARNING, "AMR decoder: out of buffer space, %d frames dropped\n", n - i);
			break;
		}
		if (is_lost) {
			amr_conceal_one(pvt, run++);
			ast_atomic_fetchadd_int(&usage.marked_lost, 1);
		} else {
			run = 0;
			amr_storage_frame(&fr[i], storage);
			if (!wideband && fr[i].ft >= 9 && fr[i].ft <= 11) {
				storage[0] = AMR_FT_NO_DATA << 3; /* SID of GSM-EFR/TDMA/PDC: not decodable here */
			}
			amr_decode_one(pvt, storage);
			if (fr[i].ft != AMR_FT_NO_DATA) {
				memcpy(apvt->last_frame, storage, sizeof(storage));
				apvt->have_last = 1;
			}
		}
		if (has_ts) {
			apvt->next_ts = ts + 20;
			apvt->have_ts = 1;
		}
	}
	if (n > 0) {
		apvt->last_nframes = n;
	}

	return 0;
}

static void lintoamr_destroy(struct ast_trans_pvt *pvt)
{
	struct amr_coder_pvt *apvt = pvt->pvt;
	const unsigned int sample_rate = pvt->t->src_codec.sample_rate;

	if (!apvt || !apvt->state) {
		return;
	}

	if (8000 == sample_rate) {
		Encoder_Interface_exit(apvt->state);
	} else if (16000 == sample_rate) {
		E_IF_exit(apvt->state);
	}
	apvt->state = NULL;
	ast_atomic_fetchadd_int(&tune_encoders, -1);

	ast_debug(3, "Destroyed encoder (%d -> AMR) %p\n", sample_rate, apvt);
}

static void amrtolin_destroy(struct ast_trans_pvt *pvt)
{
	struct amr_coder_pvt *apvt = pvt->pvt;
	const unsigned int sample_rate = pvt->t->dst_codec.sample_rate;

	if (!apvt || !apvt->state) {
		return;
	}

	if (8000 == sample_rate) {
		Decoder_Interface_exit(apvt->state);
	} else if (16000 == sample_rate) {
		D_IF_exit(apvt->state);
	}
	apvt->state = NULL;
	ast_atomic_fetchadd_int(&usage.decoders, -1);

	ast_debug(3, "Destroyed decoder (AMR -> %d) %p\n", sample_rate, apvt);
}

static struct ast_translator amrtolin = {
	.name = "amrtolin",
	.src_codec = {
		.name = "amr",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 8000,
	},
	.dst_codec = {
		.name = "slin",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 8000,
	},
	.format = "slin",
	.newpvt = amrtolin_new,
	.framein = amrtolin_framein,
	.native_plc = 1,
	.destroy = amrtolin_destroy,
	.sample = amr_sample,
	.desc_size = sizeof(struct amr_coder_pvt),
	.buffer_samples = BUFFER_SAMPLES / 2,
	/* actually: 50 * channels[6] * redundancy[5] * (mode7[31] + CRC[1] + FT[1] + CMR[1]) */
	.buf_size = BUFFER_SAMPLES,
};

static struct ast_translator lintoamr = {
	.name = "lintoamr",
	.src_codec = {
		.name = "slin",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 8000,
	},
	.dst_codec = {
		.name = "amr",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 8000,
	},
	.format = "amr",
	.newpvt = lintoamr_new,
	.framein = lintoamr_framein,
	.frameout = lintoamr_frameout,
	.destroy = lintoamr_destroy,
	.sample = slin8_sample,
	.desc_size = sizeof(struct amr_coder_pvt),
	.buffer_samples = BUFFER_SAMPLES / 2,
	.buf_size = BUFFER_SAMPLES,
};

static struct ast_translator amrtolin16 = {
	.name = "amrtolin16",
	.src_codec = {
		.name = "amrwb",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 16000,
	},
	.dst_codec = {
		.name = "slin",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 16000,
	},
	.format = "slin16",
	.newpvt = amrtolin_new,
	.framein = amrtolin_framein,
	.native_plc = 1,
	.destroy = amrtolin_destroy,
	.sample = amrwb_sample,
	.desc_size = sizeof(struct amr_coder_pvt),
	.buffer_samples = BUFFER_SAMPLES,
	/* actually: 50 * channels[6] * redundancy[5] * (mode8[60] + CRC[1] + FT[1] + CMR[1]) */
	.buf_size = BUFFER_SAMPLES * 2,
};

static struct ast_translator lin16toamr = {
	.name = "lin16toamr",
	.src_codec = {
		.name = "slin",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 16000,
	},
	.dst_codec = {
		.name = "amrwb",
		.type = AST_MEDIA_TYPE_AUDIO,
		.sample_rate = 16000,
	},
	.format = "amrwb",
	.newpvt = lintoamr_new,
	.framein = lintoamr_framein,
	.frameout = lintoamr_frameout,
	.destroy = lintoamr_destroy,
	.sample = slin16_sample,
	.desc_size = sizeof(struct amr_coder_pvt),
	.buffer_samples = BUFFER_SAMPLES,
	.buf_size = BUFFER_SAMPLES * 2,
};

/*
 * 2026-11-30: our change-mode request. Every 2 s, for each channel with our AMR encoder in its write path,
 * the loss of the peer's stream (rxploss/rxcount of the RTP instance, 10 s windows): from AMR_CMR_ON
 * percent on, our CMR asks the peer for a lower mode (AMR-WB 12.65 / AMR 7.4 kbit/s, within the mode-set)
 * - less load on a congested link -, from AMR_CMR_OFF on for the highest mode of the set for a while,
 * then no request (15) again. Under the channel lock, like ast_write() which runs the encoder.
 */
#define AMR_TUNE_MS     2000
#define AMR_TUNE_WINDOW 5
#define AMR_CMR_ON      5.0
#define AMR_CMR_OFF     2.0
#define AMR_CMR_RELEASE 100    /* frames (2 s) that ask for the highest mode */

static pthread_t tune_thread_id = AST_PTHREADT_NULL;
AST_MUTEX_DEFINE_STATIC(tune_lock);
static ast_cond_t tune_cond;
static int tune_stop;

/* the highest mode of the set that is <= want, else the lowest mode of the set */
static unsigned int amr_mode_in_set(unsigned int set, unsigned int want, unsigned int max)
{
	int m;

	if (!set) {
		return want;
	}
	for (m = want; m >= 0; m--) {
		if (set & (1u << m)) {
			return m;
		}
	}
	for (m = 0; m <= (int) max; m++) {
		if (set & (1u << m)) {
			return m;
		}
	}
	return want;
}

static void amr_tune_channel(struct ast_channel *chan)
{
	struct ast_trans_pvt *p, *enc_pvt = NULL;
	struct amr_coder_pvt *enc = NULL;
	struct ast_rtp_glue *glue;
	struct ast_rtp_instance *rtp = NULL;
	struct ast_rtp_instance_stats stats;

	ast_channel_lock(chan);
	for (p = ast_channel_writetrans(chan); p; p = p->next) {
		if (p->t && p->t->newpvt == lintoamr_new) {
			enc_pvt = p;
			enc = p->pvt;
		}
	}
	if (!enc || !enc->state) {
		goto done;
	}
	glue = ast_rtp_instance_get_glue(ast_channel_tech(chan)->type);
	if (glue && glue->get_rtp_info) {
		glue->get_rtp_info(chan, &rtp);
	}
	memset(&stats, 0, sizeof(stats));
	if (!rtp || ast_rtp_instance_get_stats(rtp, &stats, AST_RTP_INSTANCE_STAT_ALL)) {
		goto done;
	}
	if (enc->have_stats && ++enc->have_stats <= AMR_TUNE_WINDOW) {
		goto done; /* within the window */
	}
	if (enc->have_stats) {
		const unsigned int n = stats.rxcount - enc->rx_count;
		const int l = (int) (stats.rxploss - enc->rx_ploss);
		/* 2026-12-01: more lost plus received than 20 ms packets fit into the window twice is a sequence
		 * number jump, not loss: that window is ignored (pct < 0) */
		const double pct = l > 0 && n + l > 2 * (AMR_TUNE_WINDOW * AMR_TUNE_MS / 20) ? -1.0
			: n && l > 0 ? 100.0 * l / (n + l) : 0.0;
		const int wideband = 16000 == enc_pvt->t->src_codec.sample_rate;
		const unsigned int max = wideband ? 8 : 7;
		struct amr_attr *attr = ast_format_get_attribute_data(enc_pvt->f.subclass.format);
		const unsigned int set = attr ? attr->mode_set : 0;

		if (pct < 0) {
			ast_atomic_fetchadd_int(&usage.implausible, 1);
			ast_debug(1, "AMR %s: implausible loss window (sequence jump), ignored\n", ast_channel_name(chan));
			goto next; /* keep the current request */
		}
		enc->rx_loss = enc->have_stats > AMR_TUNE_WINDOW + 1 ? (enc->rx_loss + pct) / 2 : pct;
		if (!enc->cmr_low && enc->rx_loss >= AMR_CMR_ON) {
			enc->cmr_low = 1;
			ast_atomic_fetchadd_int(&usage.cmr_low, 1);
			enc->cmr_release = 0;
			enc->cmr_req = amr_mode_in_set(set, wideband ? 2 : 3, max);
			ast_log(LOG_NOTICE, "AMR%s %s: %.1f%% loss received -> CMR asks the peer for mode %u\n",
				wideband ? "-WB" : "", ast_channel_name(chan), enc->rx_loss, enc->cmr_req);
		} else if (enc->cmr_low && enc->rx_loss <= AMR_CMR_OFF) {
			enc->cmr_low = 0;
			enc->cmr_req = amr_mode_in_set(set, max, max);
			enc->cmr_release = AMR_CMR_RELEASE;
			ast_log(LOG_NOTICE, "AMR%s %s: %.1f%% loss received -> CMR asks the peer for mode %u again\n",
				wideband ? "-WB" : "", ast_channel_name(chan), enc->rx_loss, enc->cmr_req);
		}
	}
next:
	enc->have_stats = 1;
	enc->rx_count = stats.rxcount;
	enc->rx_ploss = stats.rxploss;
done:
	ao2_cleanup(rtp);
	ast_channel_unlock(chan);
}

static void *amr_tune_thread(void *data)
{
	ast_mutex_lock(&tune_lock);
	while (!tune_stop) {
		struct timeval tv = ast_tvadd(ast_tvnow(), ast_samp2tv(AMR_TUNE_MS, 1000));
		struct timespec ts = { .tv_sec = tv.tv_sec, .tv_nsec = tv.tv_usec * 1000 };

		ast_cond_timedwait(&tune_cond, &tune_lock, &ts);
		if (tune_stop) {
			break;
		}
		if (tune_encoders > 0) {
			struct ast_channel_iterator *it;
			struct ast_channel *chan;

			ast_mutex_unlock(&tune_lock);
			if ((it = ast_channel_iterator_all_new())) {
				while ((chan = ast_channel_iterator_next(it))) {
					amr_tune_channel(chan);
					ast_channel_unref(chan);
				}
				ast_channel_iterator_destroy(it);
			}
			ast_mutex_lock(&tune_lock);
		}
	}
	ast_mutex_unlock(&tune_lock);
	return NULL;
}

static char *handle_cli_amr_show(struct ast_cli_entry *e, int cmd, struct ast_cli_args *a)
{
	struct amr_usage u;

	switch (cmd) {
	case CLI_INIT:
		e->command = "amr show";
		e->usage =
			"Usage: amr show\n"
			"       Displays AMR/AMR-WB encoder/decoder utilization and what the loss handling did since the module was loaded.\n";
		return NULL;
	case CLI_GENERATE:
		return NULL;
	}
	if (a->argc != 2) {
		return CLI_SHOWUSAGE;
	}
	u = usage;
	ast_cli(a->fd, "%d/%d encoders/decoders are in use (AMR and AMR-WB).\n", tune_encoders, u.decoders);
	ast_cli(a->fd, "Lost frames:        %d concealed (sequence gaps), %d marked lost in the packet (concealed)\n",
		u.lost_concealed, u.marked_lost);
	ast_cli(a->fd, "Redundancy:         %d redundant copies skipped (already decoded); sending: see the NOTICE \"AMR: peer reports ... redundancy on/off\"\n",
		u.redundant);
	ast_cli(a->fd, "Jitter buffer:      %d empty frames filled (comfort noise in DTX pauses or concealment)\n", u.jb_frames);
	ast_cli(a->fd, "Malformed packets:  %d (treated as lost)\n", u.malformed);
	ast_cli(a->fd, "Our encoder:        %d mode requests (CMR) of the peer followed\n", u.peer_requests);
	ast_cli(a->fd, "The peer's encoder: asked %d times for a lower mode (we see loss)\n", u.cmr_low);
	ast_cli(a->fd, "Loss windows:       %d ignored as implausible (sequence jump)\n", u.implausible);
	return CLI_SUCCESS;
}

static struct ast_cli_entry cli[] = {
	AST_CLI_DEFINE(handle_cli_amr_show, "Display AMR codec utilization and loss handling."),
};

static int unload_module(void)
{
	int res;

	ast_cli_unregister_multiple(cli, ARRAY_LEN(cli));

	res = ast_unregister_translator(&amrtolin);
	res |= ast_unregister_translator(&lintoamr);
	res |= ast_unregister_translator(&amrtolin16);
	res |= ast_unregister_translator(&lin16toamr);

	if (tune_thread_id != AST_PTHREADT_NULL) {
		ast_mutex_lock(&tune_lock);
		tune_stop = 1;
		ast_cond_signal(&tune_cond);
		ast_mutex_unlock(&tune_lock);
		pthread_join(tune_thread_id, NULL);
		tune_thread_id = AST_PTHREADT_NULL;
		ast_cond_destroy(&tune_cond);
	}
	return res;
}

static int load_module(void)
{
	int res;

	res = ast_register_translator(&amrtolin);
	res |= ast_register_translator(&lintoamr);
	res |= ast_register_translator(&amrtolin16);
	res |= ast_register_translator(&lin16toamr);

	if (res) {
		unload_module();
		return AST_MODULE_LOAD_DECLINE;
	}
	ast_cli_register_multiple(cli, ARRAY_LEN(cli));
	tune_stop = 0;
	ast_cond_init(&tune_cond, NULL);
	if (ast_pthread_create_background(&tune_thread_id, NULL, amr_tune_thread, NULL)) {
		ast_log(LOG_WARNING, "AMR: no thread for the change-mode requests\n");
		tune_thread_id = AST_PTHREADT_NULL;
		ast_cond_destroy(&tune_cond);
	}

	return AST_MODULE_LOAD_SUCCESS;
}

AST_MODULE_INFO_STANDARD(ASTERISK_GPL_KEY, "AMR Coder/Decoder");
