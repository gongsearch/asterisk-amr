/* compare loss concealment variants of the OpenCORE AMR-WB decoder (tone 1 kHz, 23.85 kbit/s) */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <opencore-amrwb/dec_if.h>
#include <vo-amrwbenc/enc_if.h>
int main(void)
{
	static unsigned char st[250][62]; void *enc = E_IF_init(); int f, i;
	for (f = 0; f < 250; f++) { short pcm[320]; for (i = 0; i < 320; i++) pcm[i] = 8000 * sin(2 * M_PI * 1000 * (f * 320 + i) / 16000.0); E_IF_encode(enc, 8, pcm, st[f], 0); }
	const char *name[] = { "skip (no output)", "FT14 Q0", "FT14 Q1", "FT15 NO_DATA", "repeat last frame" };
	for (int drop = 7; drop <= 50; drop += 43)
	for (int v = 0; v < 5; v++) {
		void *dec = D_IF_init(); double eg = 0, el = 0; int ng = 0, nl = 0; short o[320];
		for (f = 0; f < 250; f++) {
			int lost = (f % drop == 3);
			unsigned char fr[62];
			if (!lost) memcpy(fr, st[f], 62);
			else if (v == 0) continue;
			else if (v == 1) fr[0] = 14 << 3;
			else if (v == 2) fr[0] = (14 << 3) | 4;
			else if (v == 3) fr[0] = 15 << 3;
			else memcpy(fr, st[f - 1], 62);
			D_IF_decode(dec, fr, o, 0);
			double e = 0; for (i = 0; i < 320; i++) e += (double) o[i] * o[i]; e = sqrt(e / 320);
			if (f < 20) continue;
			if (lost) { el += e; nl++; } else { eg += e; ng++; }
		}
		printf("loss 1/%-2d %-18s RMS good frames %5.0f  lost frames %5.0f\n", drop, name[v], eg / ng, nl ? el / nl : 0);
		D_IF_exit(dec);
	}
	return 0;
}
