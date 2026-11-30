#!/bin/bash
# unit test of amr_next_mode() (codecs/codec_amr.c): mode-set, mode-change-period, mode-change-neighbor (2026-11-30)
# usage: tests/test_mode_change.sh   (from the repository root)
set -e; T=$(mktemp -d); trap "rm -rf $T" EXIT
{
cat <<'EOF'
#include <stdio.h>
struct amr_attr { unsigned int octet_align; unsigned int mode_set:9; unsigned int mode_change_period, mode_change_capability, mode_change_neighbor, crc, robust_sorting, interleaving; int max_red; unsigned char mode_current; int vad; };
struct amr_coder_pvt { unsigned int frames; int enc_mode; };
EOF
sed -n '/^static int amr_next_mode/,/^}/p' codecs/codec_amr.c
cat <<'EOF'
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)
int main(void) {
	struct amr_coder_pvt p = { 0, -1 }; struct amr_attr a = { 0 }; int i, m, seq[8];
	/* WB, no mode-set: start mode = target 8, CMR 2 -> 2 at once */
	a.mode_current = 8; CHECK(amr_next_mode(&p, &a, 1) == 8, "start 8");
	a.mode_current = 2; CHECK(amr_next_mode(&p, &a, 1) == 2, "jump to 2");
	/* mode-set 0,2,4 (0x15): CMR 3 -> 2 (next lower in set); CMR outside below? set lowest */
	p.enc_mode = -1; a.mode_set = 0x15; a.mode_current = 4; CHECK(amr_next_mode(&p, &a, 1) == 4, "start 4");
	a.mode_current = 3; CHECK(amr_next_mode(&p, &a, 1) == 2, "cmr 3 -> 2");
	a.mode_set = 0x14; p.enc_mode = -1; a.mode_current = 1; CHECK(amr_next_mode(&p, &a, 1) == 2, "cmr 1, set {2,4} -> lowest 2");
	/* neighbor: set 0,2,4,8 (0x115), from 8 to 0 -> 4, 2, 0 */
	a.mode_set = 0x115; p.enc_mode = -1; a.mode_current = 8; amr_next_mode(&p, &a, 1);
	a.mode_change_neighbor = 1; a.mode_current = 0;
	for (i = 0; i < 4; i++) seq[i] = amr_next_mode(&p, &a, 1);
	CHECK(seq[0] == 4 && seq[1] == 2 && seq[2] == 0 && seq[3] == 0, "neighbor steps %d %d %d %d", seq[0], seq[1], seq[2], seq[3]);
	/* period 2: change only when frames is even */
	a.mode_change_neighbor = 0; a.mode_change_period = 2; a.mode_set = 0; p.enc_mode = -1; p.frames = 0; a.mode_current = 8;
	amr_next_mode(&p, &a, 1); /* frames 0 -> 1 */
	a.mode_current = 1; m = amr_next_mode(&p, &a, 1); /* frames == 1: odd, no change */
	CHECK(m == 8, "period 2: odd frame keeps 8 (got %d)", m);
	m = amr_next_mode(&p, &a, 1); CHECK(m == 1, "period 2: even frame changes to 1 (got %d)", m);
	/* NB: max 7 */
	p.enc_mode = -1; a.mode_change_period = 0; a.mode_current = 7; CHECK(amr_next_mode(&p, &a, 0) == 7, "nb 7");
	printf("%s\n", fails ? "FAILED" : "all amr_next_mode checks passed"); return fails != 0;
}
EOF
} > $T/t.c
cc -Wall -O1 -fsanitize=address,undefined -o $T/t $T/t.c && $T/t
