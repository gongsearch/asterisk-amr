import math, struct, sys, wave
w = wave.open(sys.argv[1]); sr = w.getframerate(); x = struct.unpack("<%dh" % w.getnframes(), w.readframes(w.getnframes()))
def goertzel(seg, f):
    k = 2 * math.cos(2 * math.pi * f / sr); s1 = s2 = 0
    for v in seg: s1, s2 = v + k * s1 - s2, s1
    return s1 * s1 + s2 * s2 - k * s1 * s2
blk = sr // 50; blocks = [x[i:i + blk] for i in range(0, len(x) - blk + 1, blk)]
rms = [math.sqrt(sum(v * v for v in b) / blk) for b in blocks]
start = next((i for i, r in enumerate(rms) if r > 1000), None)
body = rms[start + 5:] if start is not None else []
silent = sum(1 for r in body if r < 500)
seg = x[(start + 10) * blk:(start + 60) * blk] if start is not None else x
tot = sum(v * v for v in seg) * len(seg) / 2 or 1
print("rate %d, %.2f s, tone from block %s, median RMS %.0f, silent 20-ms blocks after start: %d of %d, 1 kHz share %.2f" % (
    sr, len(x) / sr, start, sorted(body)[len(body) // 2] if body else 0, silent, len(body), goertzel(seg, 1000) / tot))
