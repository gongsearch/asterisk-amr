/* check RTP payloads Asterisk sent: unpack with the negotiated configuration, CRC result, decodability.
   usage: check_rx <be|oa|crc|robust|il|all> <file from sip_amr_test recv:> */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <opencore-amrwb/dec_if.h>
#include "amr.h"
int main(int argc, char **argv)
{
	const char *v = argv[1]; struct amr_cfg c = {0};
	if (strcmp(v, "be")) c.aligned = 1;
	if (!strcmp(v, "crc") || !strcmp(v, "all")) c.crc = 1;
	if (!strcmp(v, "robust") || !strcmp(v, "all")) c.robust = 1;
	if (!strcmp(v, "il") || !strcmp(v, "all")) c.interleaving = 12;
	FILE *f = fopen(argv[2], "rb"); if (!f) { printf("%s: no file\n", v); return 2; } unsigned char h[6], pl[2048]; void *dec = D_IF_init();
	int pk = 0, bad = 0, frames = 0, q0 = 0, ilbad = 0; double e = 0; long ns = 0;
	while (fread(h, 1, 6, f) == 6) {
		size_t len = h[0] << 8 | h[1]; if (fread(pl, 1, len, f) != len) break;
		struct amr_frame fr[AMR_MAX_FRAMES]; unsigned cmr, ill, ilp; unsigned char st[64]; short o[320];
		int n = amr_unpack(pl, len, 1, &c, &cmr, &ill, &ilp, fr, AMR_MAX_FRAMES); pk++;
		if (n < 0) { bad++; continue; }
		if (ill || ilp) ilbad++;
		for (int i = 0; i < n; i++) {
			frames++; if (!fr[i].q) q0++;
			amr_storage_frame(&fr[i], st); D_IF_decode(dec, st, o, 0);
			if (pk > 10) for (int k = 0; k < 320; k++) { e += (double) o[k] * o[k]; ns++; }
		}
	}
	printf("%s: %d packets, %d unparsable, %d frames, %d with Q=0 (CRC), %d with ILL/ILP != 0, decoded RMS %.0f\n",
		v, pk, bad, frames, q0, ilbad, ns ? sqrt(e / ns) : 0);
	return bad || q0;
}
