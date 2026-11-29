/* Tests of include/asterisk/amr.h against OpenCORE/VisualOn (2026-11-29).
   cc -fsanitize=address,undefined test_amr.c -I. -lopencore-amrwb -lvo-amrwbenc -lopencore-amrnb -lm */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <opencore-amrnb/interf_enc.h>
#include <opencore-amrwb/dec_if.h>
#include <vo-amrwbenc/enc_if.h>
#include "amr.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; if (fails < 30) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* independent reference packer for the RFC layouts (bit by bit, straight from RFC 4867 4.3/4.4) */
static void put(unsigned char *p, size_t *pos, unsigned v, unsigned n)
{
	while (n--) { if ((v >> n) & 1) p[*pos >> 3] |= 0x80 >> (*pos & 7); (*pos)++; }
}
static unsigned crc_ref(const unsigned char *d, unsigned nbits)
{
	/* the same procedure, written differently: process bit i, LSB-first register */
	unsigned r = 0;
	for (unsigned i = 0; i < nbits; i++) {
		unsigned b = (d[i / 8] >> (7 - i % 8)) & 1, x = (r ^ b) & 1;
		r = (r >> 1) ^ (x ? 0xB8 : 0);
	}
	return r & 0xff;
}
static size_t ref_pack(unsigned char *out, int wb, const struct amr_cfg *c, unsigned cmr, unsigned ill, unsigned ilp,
	const struct amr_frame *f, int n)
{
	size_t pos = 0; int i;
	memset(out, 0, 2048);
	put(out, &pos, cmr, 4);
	if (!c->aligned) {
		for (i = 0; i < n; i++) { put(out, &pos, i < n - 1, 1); put(out, &pos, f[i].ft, 4); put(out, &pos, f[i].q, 1); }
		for (i = 0; i < n; i++) for (unsigned k = 0; k < f[i].bits; k++) put(out, &pos, (f[i].data[k / 8] >> (7 - k % 8)) & 1, 1);
		return (pos + 7) / 8;
	}
	put(out, &pos, 0, 4);
	if (c->interleaving) { put(out, &pos, ill, 4); put(out, &pos, ilp, 4); }
	for (i = 0; i < n; i++) { put(out, &pos, i < n - 1, 1); put(out, &pos, f[i].ft, 4); put(out, &pos, f[i].q, 1); put(out, &pos, 0, 2); }
	if (c->crc) for (i = 0; i < n; i++) if (f[i].bits) put(out, &pos, crc_ref(f[i].data, amr_class_a_bits(wb, f[i].ft)), 8);
	size_t base = pos / 8, longest = 0;
	for (i = 0; i < n; i++) if ((f[i].bits + 7) / 8 > longest) longest = (f[i].bits + 7) / 8;
	if (!c->robust) {
		for (i = 0; i < n; i++) { memcpy(out + base, f[i].data, (f[i].bits + 7) / 8); base += (f[i].bits + 7) / 8; }
	} else {
		for (size_t k = 0; k < longest; k++) for (i = 0; i < n; i++) if (k < (size_t) (f[i].bits + 7) / 8) out[base++] = f[i].data[k];
	}
	return base;
}

static int same(const struct amr_frame *a, const struct amr_frame *b)
{
	return a->ft == b->ft && a->q == b->q && a->bits == b->bits && !memcmp(a->data, b->data, (a->bits + 7) / 8);
}

static void run(int wb)
{
	const int fs = wb ? 320 : 160, maxmode = wb ? 8 : 7;
	void *enc = wb ? E_IF_init() : Encoder_Interface_init(0);
	static struct amr_frame frames[9][8];
	short pcm[320];
	int f, i, mode;

	/* encode a tone with every mode */
	for (mode = 0; mode <= maxmode; mode++) {
		for (f = 0; f < 8; f++) {
			unsigned char st[64];
			for (i = 0; i < fs; i++) pcm[i] = 8000 * sin(2 * M_PI * (700 + 100 * f) * (f * fs + i) / (wb ? 16000.0 : 8000.0));
			int l = wb ? E_IF_encode(enc, mode, pcm, st, 0) : Encoder_Interface_Encode(enc, mode, pcm, st, 0);
			CHECK(l > 0, "encode");
			CHECK(((st[0] >> 2) & 1) == 1, "encoder Q bit not set (mode %d)", mode);
			CHECK(amr_frame_from_storage(wb, st, &frames[mode][f]) == 0, "from storage");
			unsigned char back[64]; amr_storage_frame(&frames[mode][f], back);
			CHECK(!memcmp(back, st, l), "storage round trip mode %d", mode);
		}
	}
	const struct amr_cfg cfgs[] = {
		{0, 0, 0, 0}, {1, 0, 0, 0}, {1, 1, 0, 0}, {1, 0, 1, 0}, {1, 0, 0, 6}, {1, 1, 1, 6}, {1, 1, 0, 6}, {1, 0, 1, 6},
	};
	for (unsigned ci = 0; ci < sizeof(cfgs) / sizeof(cfgs[0]); ci++) {
		const struct amr_cfg *c = &cfgs[ci];
		for (mode = 0; mode <= maxmode; mode++) {
			for (int n = 1; n <= 4; n++) {
				struct amr_frame in[4], outf[AMR_MAX_FRAMES];
				for (i = 0; i < n; i++) in[i] = frames[(mode + i) % (maxmode + 1)][i]; /* mixed modes */
				if (n == 3) { in[1].ft = AMR_FT_NO_DATA; in[1].bits = 0; } /* a NO_DATA entry in the middle */
				unsigned char pl[2048], ref[2048];
				unsigned ill = c->interleaving ? 2 : 0, ilp = c->interleaving ? 1 : 0, cmr, oill, oilp;
				size_t len = amr_pack(pl, sizeof(pl), wb, c, 5, ill, ilp, in, n);
				size_t rlen = ref_pack(ref, wb, c, 5, ill, ilp, in, n);
				CHECK(len == rlen && !memcmp(pl, ref, len), "cfg %u mode %d n %d: pack differs from reference (%zu/%zu)", ci, mode, n, len, rlen);
				int got = amr_unpack(pl, len, wb, c, &cmr, &oill, &oilp, outf, AMR_MAX_FRAMES);
				CHECK(got == n && cmr == 5 && oill == ill && oilp == ilp, "cfg %u mode %d n %d: unpack %d", ci, mode, n, got);
				for (i = 0; i < n && i < got; i++) CHECK(same(&in[i], &outf[i]), "cfg %u mode %d n %d frame %d differs", ci, mode, n, i);
				for (size_t t = 0; t < len; t++)
					CHECK(amr_unpack(pl, t, wb, c, &cmr, &oill, &oilp, outf, AMR_MAX_FRAMES) < 0, "cfg %u: truncated %zu/%zu accepted", ci, t, len);
				CHECK(amr_pack(pl, len - 1, wb, c, 5, ill, ilp, in, n) == 0, "pack overflow not detected");
				if (c->crc) {
					/* flip a class A bit of frame 0 -> q=0; flip a class B bit -> q stays */
					size_t off = len - 1;
					unsigned char bad[2048]; memcpy(bad, pl, len);
					struct amr_frame tmp[4]; memcpy(tmp, in, sizeof(tmp));
					tmp[0].data[0] ^= 0x80; /* d(0) is class A */
					size_t l2 = ref_pack(bad, wb, &(struct amr_cfg){c->aligned, 0, c->robust, c->interleaving}, 5, ill, ilp, tmp, n);
					(void) l2; (void) off;
					/* rebuild: same CRC list as the original, data of tmp */
					unsigned char p2[2048]; size_t l3 = amr_pack(p2, sizeof(p2), wb, c, 5, ill, ilp, tmp, n);
					size_t crcpos = 1 + (c->interleaving ? 1 : 0) + n;
					memcpy(p2 + crcpos, pl + crcpos, 1); /* keep the CRC of the undamaged frame 0 */
					got = amr_unpack(p2, l3, wb, c, &cmr, &oill, &oilp, outf, AMR_MAX_FRAMES);
					CHECK(got == n && outf[0].q == 0, "class A bit error not detected (cfg %u mode %d)", ci, mode);
					CHECK(n < 2 || outf[n - 1].q == 1, "CRC of other frame wrong");
					int a = amr_class_a_bits(wb, in[0].ft);
					if (in[0].bits > a) {
						memcpy(tmp, in, sizeof(tmp));
						tmp[0].data[a / 8] ^= 0x80 >> (a % 8); /* first class B bit */
						l3 = amr_pack(p2, sizeof(p2), wb, c, 5, ill, ilp, tmp, n);
						memcpy(p2 + crcpos, pl + crcpos, 1);
						got = amr_unpack(p2, l3, wb, c, &cmr, &oill, &oilp, outf, AMR_MAX_FRAMES);
						CHECK(got == n && outf[0].q == 1, "class B bit error flagged (cfg %u mode %d)", ci, mode);
					}
				}
			}
		}
	}
	/* ILP > ILL must be rejected; reserved FT; endless ToC */
	{
		struct amr_cfg c = {1, 0, 0, 6}; unsigned char pl[64] = {0x50, 0x13, 0x00}; unsigned cmr, a, b; struct amr_frame o[AMR_MAX_FRAMES];
		CHECK(amr_unpack(pl, 3, wb, &c, &cmr, &a, &b, o, AMR_MAX_FRAMES) < 0, "ILP > ILL accepted");
		struct amr_cfg be = {0}; unsigned char r[8] = {0xf0, 0x00}; size_t pos = 4;
		put(r, &pos, 0, 1); put(r, &pos, wb ? 11 : 13, 4);
		CHECK(amr_unpack(r, 8, wb, &be, &cmr, &a, &b, o, AMR_MAX_FRAMES) < 0, "reserved FT accepted");
		memset(pl, 0xff, sizeof(pl));
		CHECK(amr_unpack(pl, 64, wb, &c, &cmr, &a, &b, o, AMR_MAX_FRAMES) < 0, "endless ToC accepted");
	}
	/* decode a canonical 3-frame packet after unpack: audible */
	if (wb) {
		void *dec = D_IF_init(); short o[320]; double e = 0; unsigned char st[64], pl[512]; unsigned cmr, a, b;
		struct amr_frame of[AMR_MAX_FRAMES]; struct amr_cfg be = {0};
		size_t len = amr_pack(pl, sizeof(pl), 1, &be, 15, 0, 0, frames[8], 3);
		int n = amr_unpack(pl, len, 1, &be, &cmr, &a, &b, of, AMR_MAX_FRAMES);
		for (f = 0; f < n; f++) { amr_storage_frame(&of[f], st); D_IF_decode(dec, st, o, 0); }
		for (i = 0; i < 320; i++) e += (double) o[i] * o[i];
		CHECK(sqrt(e / 320) > 1000, "decoded RMS %.0f", sqrt(e / 320));
		D_IF_exit(dec);
	}
	if (wb) E_IF_exit(enc); else Encoder_Interface_exit(enc);
}

int main(void)
{
	run(0);
	run(1);
	printf("%s (%d checks, %d failures)\n", fails ? "FAILED" : "all tests passed", checks, fails);
	return fails != 0;
}
