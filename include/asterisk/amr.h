#ifndef _AST_FORMAT_AMR_H_
#define _AST_FORMAT_AMR_H_

#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct amr_attr {
	unsigned int octet_align;
	unsigned int mode_set:9;
	unsigned int mode_change_period;
	unsigned int mode_change_capability;
	unsigned int mode_change_neighbor;
	unsigned int crc;
	unsigned int robust_sorting;
	unsigned int interleaving;
	int max_red;
	/* internal variables for transcoding module */
	unsigned char mode_current; /* see amr_clone for default */
	int vad;                    /* see amr_clone for default */
};

/*
 * RTP payload format of AMR and AMR-WB (RFC 4867 section 4), 2026-11-29.
 *
 * Inside Asterisk, every AMR/AMR-WB frame carries the payload in one canonical form:
 * bandwidth-efficient, frames in time order, no CRC, no robust sorting, no interleaving.
 * res_rtp_asterisk converts from/to the configuration negotiated per call leg
 * (octet-align, crc, robust-sorting, interleaving); codec_amr and the sample counting
 * in main/codec_builtin.c only see the canonical form.
 */

#define AMR_MAX_FRAMES 16  /* frames per packet we handle (RFC: up to 12 for ptime 240) */
#define AMR_FT_SPEECH_LOST 14 /* AMR-WB only */
#define AMR_FT_NO_DATA 15

/* payload configuration of one call leg (from the SDP fmtp) */
struct amr_cfg {
	unsigned int aligned;
	unsigned int crc;
	unsigned int robust;
	unsigned int interleaving; /* 0: no interleaving header; else max frame-blocks per group */
};

/* one frame: frame type, quality bit and the frame bits d(0).. (importance order), MSB first */
struct amr_frame {
	unsigned char ft;
	unsigned char q;
	unsigned short bits;
	unsigned char data[61];
};

static inline void amr_cfg_get(const struct amr_attr *a, struct amr_cfg *c)
{
	memset(c, 0, sizeof(*c));
	if (a) {
		c->aligned = a->octet_align ? 1 : 0;
		c->crc = a->crc ? 1 : 0;
		c->robust = a->robust_sorting ? 1 : 0;
		c->interleaving = a->interleaving;
	}
	if (c->crc || c->robust || c->interleaving) {
		c->aligned = 1; /* RFC 4867 section 8.1: all three imply octet-aligned */
	}
}

static inline int amr_cfg_canonical(const struct amr_cfg *c)
{
	return !c->aligned && !c->crc && !c->robust && !c->interleaving;
}

static inline int amr_cfg_equal(const struct amr_cfg *a, const struct amr_cfg *b)
{
	return a->aligned == b->aligned && a->crc == b->crc && a->robust == b->robust
		&& !a->interleaving == !b->interleaving;
}

/* bits per frame type; -1: reserved frame type (payload invalid) */
static inline int amr_frame_bits(int wideband, unsigned int ft)
{
	/* RFC 4867 table 1 (AMR, incl. SIDs of GSM-EFR/TDMA/PDC) and 3GPP TS 26.201 table A.1b (AMR-WB) */
	static const short nb[16] = { 95, 103, 118, 134, 148, 159, 204, 244, 39, 43, 38, 37, -1, -1, -1, 0 };
	static const short wb[16] = { 132, 177, 253, 285, 317, 365, 397, 461, 477, 40, -1, -1, -1, -1, 0, 0 };

	return (wideband ? wb : nb)[ft & 0x0f];
}

/* class A bits (covered by the frame CRC): RFC 4867 table 1, 3GPP TS 26.201 table 2, SID = all bits */
static inline int amr_class_a_bits(int wideband, unsigned int ft)
{
	static const short nb[16] = { 42, 49, 55, 58, 61, 75, 65, 81, 39, 43, 38, 37, 0, 0, 0, 0 };
	static const short wb[16] = { 54, 64, 72, 72, 72, 72, 72, 72, 72, 40, 0, 0, 0, 0, 0, 0 };

	return (wideband ? wb : nb)[ft & 0x0f];
}

/* RFC 4867 section 4.4.2.1: C(x) = 1 + x^2 + x^3 + x^4 + x^8, register shifted right, 0xB8 */
static inline unsigned char amr_crc(const unsigned char *d, unsigned int nbits)
{
	unsigned char reg = 0;
	unsigned int i;

	for (i = 0; i < nbits; i++) {
		const int x = (reg & 1) ^ ((d[i >> 3] >> (7 - (i & 7))) & 1);

		reg >>= 1;
		if (x) {
			reg ^= 0xB8;
		}
	}
	return reg;
}

static inline unsigned int amr_getbits(const unsigned char *p, size_t pos, unsigned int n)
{
	unsigned int v = 0;

	while (n--) {
		v = (v << 1) | ((p[pos >> 3] >> (7 - (pos & 7))) & 1);
		pos++;
	}
	return v;
}

static inline void amr_putbits(unsigned char *p, size_t *pos, unsigned int v, unsigned int n)
{
	while (n--) {
		if ((v >> n) & 1) {
			p[*pos >> 3] |= 0x80 >> (*pos & 7);
		} else {
			p[*pos >> 3] &= ~(0x80 >> (*pos & 7));
		}
		(*pos)++;
	}
}

static inline void amr_copybits(unsigned char *dst, const unsigned char *src, size_t srcpos, unsigned int n)
{
	unsigned int i;

	memset(dst, 0, (n + 7) / 8);
	for (i = 0; i < n; i++) {
		if ((src[(srcpos + i) >> 3] >> (7 - ((srcpos + i) & 7))) & 1) {
			dst[i >> 3] |= 0x80 >> (i & 7);
		}
	}
}

/*
 * Unpack an RTP payload of the given configuration into frames (in payload order).
 * For interleaving, ill and ilp return the header (else 0). Frames whose CRC does not
 * match get q = 0. Returns the number of frames (1..max) or -1 if malformed/truncated.
 */
static inline int amr_unpack(const unsigned char *p, size_t len, int wideband, const struct amr_cfg *c,
	unsigned int *cmr, unsigned int *ill, unsigned int *ilp, struct amr_frame *fr, int max)
{
	const size_t nbits = len * 8;
	unsigned char crc[AMR_MAX_FRAMES];
	size_t pos;
	int n = 0, i, follow;

	*ill = *ilp = 0;
	if (!p || max > AMR_MAX_FRAMES) {
		return -1;
	}
	if (!c->aligned) {
		if (nbits < 10) {
			return -1;
		}
		*cmr = amr_getbits(p, 0, 4);
		pos = 4;
		do {
			int bits;

			if (n >= max || pos + 6 > nbits) {
				return -1;
			}
			follow = amr_getbits(p, pos, 1);
			fr[n].ft = amr_getbits(p, pos + 1, 4);
			fr[n].q = amr_getbits(p, pos + 5, 1);
			pos += 6;
			if ((bits = amr_frame_bits(wideband, fr[n].ft)) < 0) {
				return -1;
			}
			fr[n++].bits = bits;
		} while (follow);
		for (i = 0; i < n; i++) {
			if (pos + fr[i].bits > nbits) {
				return -1;
			}
			amr_copybits(fr[i].data, p, pos, fr[i].bits);
			pos += fr[i].bits;
		}
		return n;
	}

	/* octet-aligned: [CMR|R] [ILL|ILP] ToC... CRC... data */
	if (len < 2) {
		return -1;
	}
	*cmr = p[0] >> 4;
	pos = 1;
	if (c->interleaving) {
		*ill = p[1] >> 4;
		*ilp = p[1] & 0x0f;
		if (*ilp > *ill) {
			return -1; /* RFC 4867 section 4.4.1: SHOULD be discarded */
		}
		pos = 2;
	}
	do {
		int bits;

		if (n >= max || pos >= len) {
			return -1;
		}
		follow = p[pos] >> 7;
		fr[n].ft = (p[pos] >> 3) & 0x0f;
		fr[n].q = (p[pos] >> 2) & 0x01;
		pos++;
		if ((bits = amr_frame_bits(wideband, fr[n].ft)) < 0) {
			return -1;
		}
		fr[n++].bits = bits;
	} while (follow);
	if (c->crc) {
		for (i = 0; i < n; i++) {
			if (fr[i].bits) { /* no CRC for FT 14/15 */
				if (pos >= len) {
					return -1;
				}
				crc[i] = p[pos++];
			}
		}
	}
	if (!c->robust) {
		for (i = 0; i < n; i++) {
			const size_t bytes = (fr[i].bits + 7) / 8;

			if (pos + bytes > len) {
				return -1;
			}
			amr_copybits(fr[i].data, p, pos * 8, fr[i].bits);
			pos += bytes;
		}
	} else {
		/* robust sorting (section 4.4.4): octet k of every frame, frame after frame */
		size_t k, longest = 0;

		for (i = 0; i < n; i++) {
			longest = (fr[i].bits + 7) / 8 > longest ? (fr[i].bits + 7) / 8 : longest;
		}
		for (k = 0; k < longest; k++) {
			for (i = 0; i < n; i++) {
				if (k < (fr[i].bits + 7) / 8) {
					if (pos >= len) {
						return -1;
					}
					fr[i].data[k] = p[pos++];
				}
			}
		}
		for (i = 0; i < n; i++) { /* clear the padding bits of the last octet */
			if (fr[i].bits & 7) {
				fr[i].data[fr[i].bits / 8] &= (unsigned char) (0xff00 >> (fr[i].bits & 7));
			}
		}
	}
	if (c->crc) {
		for (i = 0; i < n; i++) {
			if (fr[i].bits && amr_crc(fr[i].data, amr_class_a_bits(wideband, fr[i].ft)) != crc[i]) {
				fr[i].q = 0; /* section 4.4.2.1: class A bits damaged */
			}
		}
	}
	return n;
}

/*
 * Pack frames into an RTP payload of the given configuration (ILL/ILP used only with interleaving).
 * Returns the payload length, or 0 if it does not fit into outlen.
 */
static inline size_t amr_pack(unsigned char *out, size_t outlen, int wideband, const struct amr_cfg *c,
	unsigned int cmr, unsigned int ill, unsigned int ilp, const struct amr_frame *fr, int n)
{
	size_t need, pos;
	int i;

	(void) wideband;
	if (n < 1 || n > AMR_MAX_FRAMES) {
		return 0;
	}
	if (!c->aligned) {
		size_t bits = 4 + 6 * n;

		for (i = 0; i < n; i++) {
			bits += fr[i].bits;
		}
		need = (bits + 7) / 8;
		if (need > outlen) {
			return 0;
		}
		memset(out, 0, need);
		pos = 0;
		amr_putbits(out, &pos, cmr, 4);
		for (i = 0; i < n; i++) {
			amr_putbits(out, &pos, i < n - 1, 1);
			amr_putbits(out, &pos, fr[i].ft, 4);
			amr_putbits(out, &pos, fr[i].q, 1);
		}
		for (i = 0; i < n; i++) {
			unsigned int k;

			for (k = 0; k < fr[i].bits; k++) {
				amr_putbits(out, &pos, (fr[i].data[k >> 3] >> (7 - (k & 7))) & 1, 1);
			}
		}
		return need;
	}

	need = 1 + (c->interleaving ? 1 : 0) + n;
	for (i = 0; i < n; i++) {
		need += (fr[i].bits + 7) / 8 + (c->crc && fr[i].bits ? 1 : 0);
	}
	if (need > outlen) {
		return 0;
	}
	pos = 0;
	out[pos++] = (cmr & 0x0f) << 4;
	if (c->interleaving) {
		out[pos++] = ((ill & 0x0f) << 4) | (ilp & 0x0f);
	}
	for (i = 0; i < n; i++) {
		out[pos++] = ((i < n - 1) << 7) | ((fr[i].ft & 0x0f) << 3) | ((fr[i].q & 1) << 2);
	}
	if (c->crc) {
		for (i = 0; i < n; i++) {
			if (fr[i].bits) {
				out[pos++] = amr_crc(fr[i].data, amr_class_a_bits(wideband, fr[i].ft));
			}
		}
	}
	if (!c->robust) {
		for (i = 0; i < n; i++) {
			const size_t bytes = (fr[i].bits + 7) / 8;

			memcpy(out + pos, fr[i].data, bytes);
			pos += bytes;
		}
	} else {
		size_t k, longest = 0;

		for (i = 0; i < n; i++) {
			longest = (fr[i].bits + 7) / 8 > longest ? (fr[i].bits + 7) / 8 : longest;
		}
		for (k = 0; k < longest; k++) {
			for (i = 0; i < n; i++) {
				if (k < (fr[i].bits + 7) / 8) {
					out[pos++] = fr[i].data[k];
				}
			}
		}
	}
	return pos;
}

/* frame in the "MIME storage format" (RFC 4867 section 5.3) the OpenCORE decoders expect */
static inline void amr_storage_frame(const struct amr_frame *f, unsigned char *out)
{
	out[0] = (f->ft << 3) | (f->q << 2);
	memcpy(out + 1, f->data, (f->bits + 7) / 8);
}

/* frame from the storage format (as produced by the OpenCORE/VisualOn encoders) */
static inline int amr_frame_from_storage(int wideband, const unsigned char *in, struct amr_frame *f)
{
	const int bits = amr_frame_bits(wideband, (in[0] >> 3) & 0x0f);

	if (bits < 0) {
		return -1;
	}
	f->ft = (in[0] >> 3) & 0x0f;
	f->q = (in[0] >> 2) & 0x01;
	f->bits = bits;
	memcpy(f->data, in + 1, (bits + 7) / 8);
	if (bits & 7) {
		f->data[bits / 8] &= (unsigned char) (0xff00 >> (bits & 7));
	}
	return 0;
}

#endif /* _AST_FORMAT_AMR_H */
