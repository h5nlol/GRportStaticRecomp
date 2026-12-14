#!/usr/bin/env python3
"""Analyse probe_obj.bin (GR_PROBE_OBJ=1, attack_timing.md section 13).
Record: f64 t, u32 tag, u32 caller lr, u32 r1 (player), player[0..0x2c00), (*(player+4))[0..0x100).
usage:
  probe_obj_analyze.py turn  file t0 t1        on-foot facing (quat player+0xc0): remaining-angle ratio per frame, 90 % time
  probe_obj_analyze.py spin  file t0 t1 [off]  body quaternion (default player+0x88, float): angular speed per 0.1 s, total
  probe_obj_analyze.py dump  file t0 t1 off    print the float4 at player+off per record"""
import struct, sys, math

REC = 8 + 12 + 0x2c00 + 0x100
TAGS = {0x8142d2cc: "Idle", 0x8142abd0: "Float", 0x81433904: "Run"}


def load(p):
    data = open(p, "rb").read()
    out = []
    for i in range(0, len(data) - REC + 1, REC):
        t, = struct.unpack_from("<d", data, i)
        tag, lr, pl = struct.unpack_from("<3I", data, i + 8)
        out.append((t, tag, lr, pl, data[i + 20:i + 20 + 0x2c00], data[i + 20 + 0x2c00:i + REC]))
    return out


def vec(b, o, n=4):
    return struct.unpack_from("<%df" % n, b, o)


def qmul(a, b):
    x1, y1, z1, w1 = a; x2, y2, z2, w2 = b
    return (w1*x2 + x1*w2 + y1*z2 - z1*y2, w1*y2 - x1*z2 + y1*w2 + z1*x2, w1*z2 + x1*y2 - y1*x2 + z1*w2, w1*w2 - x1*x2 - y1*y2 - z1*z2)


def turn(rows):
    rows = [r for r in rows if r[1] != 0x8142d2cc]
    ys, prev, acc = [], None, 0.0
    for r in rows:
        x, y, z, w = vec(r[4], 0xc0)
        a = math.degrees(2 * math.atan2(y, w))
        acc = a if prev is None else acc + ((a - prev + 180) % 360 - 180)
        prev = a; ys.append((r[0], acc))
    tgt = ys[-1][1]; rem = [tgt - y for _, y in ys]
    ratios = [rem[i] / rem[i - 1] for i in range(1, min(12, len(rem))) if abs(rem[i - 1]) > 1]
    print(f"start {ys[0][1]:.1f} end {tgt:.1f} ratio/frame", " ".join("%.3f" % x for x in ratios))
    for (t, _), r in zip(ys, rem):
        if abs(r) < 0.1 * abs(rem[0]):
            print("90%% of the turn after %.3f s" % (t - ys[0][0])); break


def spin(rows, off, t0, step=0.1):
    tot, bins = 0.0, {}
    for i in range(1, len(rows)):
        a = vec(rows[i - 1][4], off); b = vec(rows[i][4], off); dt = rows[i][0] - rows[i - 1][0]
        d = qmul(b, (-a[0], -a[1], -a[2], a[3]))
        da = math.degrees(2 * math.acos(min(1.0, abs(d[3])))); tot += da
        k = int((rows[i][0] - t0) // step); s = bins.setdefault(k, [0.0, 0.0]); s[0] += da; s[1] += dt
    print("total deg %.1f" % tot)
    print("deg/s per %.1f s:" % step, " ".join("%.0f" % (v[0] / v[1] if v[1] else 0) for _, v in sorted(bins.items())))


def main():
    if len(sys.argv) < 5:
        print(__doc__); return
    mode, fn, t0, t1 = sys.argv[1], sys.argv[2], float(sys.argv[3]), float(sys.argv[4])
    rows = [r for r in load(fn) if t0 <= r[0] <= t1]
    if mode == "turn":
        turn(rows)
    elif mode == "spin":
        spin(rows, int(sys.argv[5], 16) if len(sys.argv) > 5 else 0x88, t0)
    else:
        off = int(sys.argv[5], 16)
        for r in rows:
            print(f"{r[0]:9.4f} {TAGS.get(r[1], hex(r[1])):5s} lr={r[2]:08x}", " ".join("%.4f" % v for v in vec(r[4], off)))


if __name__ == "__main__":
    main()
