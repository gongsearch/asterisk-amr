/* Generate AMR-WB RTP payloads (1 kHz tone, 23.85 kbit/s) for the live decoder test.
   GEN_PCM=<16 kHz s16le file>: encode that speech instead of the tone (<seconds> 0 = the whole file). (2026-12-01)
   usage: gen_pkts <be|oa|crc|robust|il|all> <frames per packet N> <ILL> <seconds> <outfile> [red]
   file: per packet uint16 length, uint32 index of its first frame (big endian), payload.
   With interleaving, packet p of a group carries frames n+p, n+p+(L+1), ... (RFC 4867 4.4.1).
   red (2026-11-30, with N=1, no interleaving): every packet also carries the frame before it (redundancy,
   RFC 4867 4.5), its index is that of the earlier frame. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vo-amrwbenc/enc_if.h>
#include "amr.h"

int main(int argc, char **argv)
{
	const char *v = argv[1];
	int N = atoi(argv[2]), L = atoi(argv[3]) + 1, secs = atoi(argv[4]);
	struct amr_cfg c = { 0, };
	FILE *o = fopen(argv[5], "wb");
	void *enc = E_IF_init();
	int total = secs * 50, f, i;
	static struct amr_frame fr[50 * 60];
	FILE *pf = getenv("GEN_PCM") ? fopen(getenv("GEN_PCM"), "rb") : NULL;
	if (pf && !secs) { fseek(pf, 0, SEEK_END); total = ftell(pf) / 640; rewind(pf); }
	if (total > 50 * 60) total = 50 * 60;

	if (strcmp(v, "be")) c.aligned = 1;
	if (!strcmp(v, "crc") || !strcmp(v, "all")) c.crc = 1;
	if (!strcmp(v, "robust") || !strcmp(v, "all")) c.robust = 1;
	if (!strcmp(v, "il") || !strcmp(v, "all")) c.interleaving = 12;
	if (!c.interleaving) L = 1;
	const int red = argc > 6 && !strcmp(argv[6], "red") && N == 1 && L == 1;
	for (f = 0; f < total; f++) {
		short pcm[320]; unsigned char st[64];
		if (pf) { if (fread(pcm, 2, 320, pf) != 320) memset(pcm, 0, sizeof(pcm)); }
		else for (i = 0; i < 320; i++) pcm[i] = 8000 * sin(2 * M_PI * 1000 * (f * 320 + i) / 16000.0);
		E_IF_encode(enc, 8, pcm, st, 0);
		amr_frame_from_storage(1, st, &fr[f]);
	}
	for (int g = 0; g + N * L <= total; g += N * L) {
		for (int p = 0; p < L; p++) {
			struct amr_frame pk[AMR_MAX_FRAMES]; unsigned char pl[1500];
			for (int j = 0; j < N; j++) pk[j] = fr[g + p + j * L];
			int np = N; unsigned idx = g + p;
			if (red && g > 0) { pk[1] = pk[0]; pk[0] = fr[g - 1]; np = 2; idx = g - 1; }
			size_t len = amr_pack(pl, sizeof(pl), 1, &c, 15, L - 1, p, pk, np);
			fputc(len >> 8, o); fputc(len & 255, o);
			fputc(idx >> 24, o); fputc((idx >> 16) & 255, o); fputc((idx >> 8) & 255, o); fputc(idx & 255, o);
			fwrite(pl, 1, len, o);
		}
	}
	fclose(o);
	return 0;
}
