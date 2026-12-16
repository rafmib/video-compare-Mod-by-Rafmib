"""Float64 reference of the shared HDR->SDR display transform (tone_map.cpp) and comparison with the native output.

usage:
  python tests/tone_reference.py gen <in.u16>          writes the synthetic inputs (PQ grey ramp + BT.2020 colour chart)
  python tests/tone_reference.py check <in.u16> <dir>  compares <dir>/<case>.u16/.u8 (from test_tone_map dump) with the model

The Mobius profile and the preview look are modelled here in float64, per pixel (4:4:4), with the primitives of the
`ref` class below (pq_eotf, mobius, P2020_709, inv1886, rgb2yuv, yuv2rgb, eq_luts): video-compare maps every pixel after
swscale's chroma upsampling, so a 4:2:0 round trip before the preview look is not part of the comparison.
The BT.2390 profile and the HLG decoding are implemented here from the ITU formulas (independently of tone_map.cpp).
"""
import os
import sys

import numpy as np

SOURCE = "local float64 primitives"


class ref:  # noqa: N801
    M1, M2 = 2610 / 16384, 2523 / 4096 * 128
    C1, C2, C3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32

    @staticmethod
    def pq_eotf(x):
        x = np.maximum(x, 0.0)
        p = x ** (1 / ref.M2)
        num = np.maximum(p - ref.C1, 0.0)
        den = ref.C2 - ref.C3 * p
        return np.where(x > 0, (num / den) ** (1 / ref.M1), 0.0)

    @staticmethod
    def mobius(sig, j=0.35, peak=100.0):
        a = -j * j * (peak - 1.0) / (j * j - 2.0 * j + peak)
        b = (j * j - 2.0 * j * peak + peak) / max(peak - 1.0, 1e-6)
        return np.where(sig <= j, sig, (b * b + 2.0 * b * j + j * j) / (b - a) * (sig + a) / (sig + b))

    @staticmethod
    def inv1886(x):
        return np.where(x < 0, 0.0, np.abs(x) ** (1 / 2.4))

    @staticmethod
    def rgb2yuv(r, g, b, kr, kb):
        kg = 1 - kr - kb
        y = kr * r + kg * g + kb * b
        return y, (b - y) / (2 * (1 - kb)), (r - y) / (2 * (1 - kr))

    @staticmethod
    def yuv2rgb(y, u, v, kr, kb):
        kg = 1 - kr - kb
        r = y + 2 * (1 - kr) * v
        b = y + 2 * (1 - kb) * u
        g = (y - kr * r - kb * b) / kg
        return r, g, b

    @staticmethod
    def eq_luts():
        v = np.arange(65536, dtype=np.float64)
        ly = np.clip(65280 * np.power(np.maximum(1.06 * (v / 65280 - 0.5) + 0.535, 0), 1 / 1.12), 0, 65535)
        lc = np.clip((v - 32768) * 1.06 + 32512, 0, 65535)
        return ly, lc

    @staticmethod
    def primaries_matrix(src, dst, white=(0.3127, 0.3290)):
        def rgb2xyz(p):
            xyz = np.array([[x / y, 1.0, (1 - x - y) / y] for (x, y) in p]).T
            wv = np.array([white[0] / white[1], 1.0, (1 - white[0] - white[1]) / white[1]])
            s = np.linalg.solve(xyz, wv)
            return xyz * s
        return np.linalg.inv(rgb2xyz(dst)) @ rgb2xyz(src)

ref.P2020_709 = ref.primaries_matrix([(0.708, 0.292), (0.170, 0.797), (0.131, 0.046)], [(0.640, 0.330), (0.300, 0.600), (0.150, 0.060)])

PQ_M1, PQ_M2 = 2610 / 16384, 2523 / 4096 * 128
PQ_C1, PQ_C2, PQ_C3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
REF_WHITE = 203.0

# name, mode, ev, peak, look, transfer  (must match kCases in tests/test_tone_map.cpp)
CASES = [
    ("mobius_look", "mobius", 0.0, 1000.0, True, "pq"),
    ("mobius_nolook", "mobius", 0.0, 1000.0, False, "pq"),
    ("mobius_look_ev+1.5", "mobius", 1.5, 1000.0, True, "pq"),
    ("mobius_nolook_ev-2", "mobius", -2.0, 1000.0, False, "pq"),
    ("bt2390_p1000", "bt2390", 0.0, 1000.0, True, "pq"),
    ("bt2390_p4000", "bt2390", 0.0, 4000.0, True, "pq"),
    ("bt2390_p1000_ev+1", "bt2390", 1.0, 1000.0, True, "pq"),
    ("hlg_mobius_look", "mobius", 0.0, 1000.0, True, "hlg"),
    ("hlg_bt2390_p1000", "bt2390", 0.0, 1000.0, True, "hlg"),
]


def pq_inv(y):
    y = np.maximum(y, 0.0)
    p = y ** PQ_M1
    return ((PQ_C1 + PQ_C2 * p) / (1 + PQ_C3 * p)) ** PQ_M2


def hlg_inv_oetf(v):
    a = 0.17883277
    b = 1 - 4 * a
    c = 0.5 - a * np.log(4 * a)
    v = np.maximum(v, 0.0)
    return np.where(v <= 0.5, v * v / 3.0, (np.exp((np.maximum(v, 0.5) - c) / a) + b) / 12.0)


def eetf_nits(nits, peak, target=REF_WHITE):
    """BT.2390 EETF in PQ space, source [0, peak] -> target [0, target], no black lift."""
    if peak <= target:
        return np.minimum(nits, target)
    max_i = pq_inv(peak / 10000.0)
    max_lum = pq_inv(target / 10000.0) / max_i
    ks = 1.5 * max_lum - 0.5
    e1 = np.minimum(pq_inv(nits / 10000.0) / max_i, 1.0)
    t = np.clip((e1 - ks) / (1 - ks), 0, None)
    p = (2 * t**3 - 3 * t**2 + 1) * ks + (t**3 - 2 * t**2 + t) * (1 - ks) + (-2 * t**3 + 3 * t**2) * max_lum
    e2 = np.where(e1 > ks, p, e1)
    return np.where(nits > 0, ref.pq_eotf(e2 * max_i) * 10000.0, 0.0)


def model(codes, mode, ev, peak, look, transfer):
    """codes: (N, 3) uint16 non-linear BT.2020 R'G'B' full range -> display values (N, 3) in 0..1."""
    x = codes.astype(np.float64) / 65535.0
    if transfer == "pq":
        lin = ref.pq_eotf(x) * 100.0  # zscale transfer=linear npl=100: 1.0 = 100 nits
    else:
        e = hlg_inv_oetf(x)
        ys = 0.2627 * e[:, 0] + 0.6780 * e[:, 1] + 0.0593 * e[:, 2]
        lin = e * (10.0 * np.power(np.maximum(ys, 0), 0.2))[:, None]  # BT.2100 OOTF, Lw = 1000 nits, gamma 1.2
    lin = lin * 2.0**ev
    sig = np.maximum(lin.max(axis=1), 1e-6)
    if mode == "mobius":
        curve = ref.mobius(sig, 0.35, 100.0)
        norm = 1.0
    else:
        curve = eetf_nits(sig * 100.0, peak) / 100.0
        norm = 100.0 / REF_WHITE
    lin = lin * (curve / sig * norm)[:, None]
    l709 = lin @ ref.P2020_709.T
    if mode == "bt2390":
        mn = l709.min(axis=1)
        y = l709 @ np.array([0.2126, 0.7152, 0.0722])
        t = np.where((mn < 0) & (y > 0), y / np.where(y - mn > 0, y - mn, 1), 1.0)
        l709 = np.where((mn < 0)[:, None], np.where((y > 0)[:, None], y[:, None] + t[:, None] * (l709 - y[:, None]), 0.0), l709)
        return np.clip(np.clip(l709, 0, 1) ** (1 / 2.4), 0, 1)
    rp = ref.inv1886(l709)
    if look:
        ly, lc = ref.eq_luts()
        ly = np.floor(ly)  # lutyuv / egpg store integers (truncation)
        lc = np.floor(lc)
        Y, U, V = ref.rgb2yuv(rp[:, 0], rp[:, 1], rp[:, 2], 0.2126, 0.0722)
        Y16 = np.clip(np.round(4096 + 56064 * Y), 0, 65535).astype(np.int64)
        U16 = np.clip(np.round(32768 + 57344 * U), 0, 65535).astype(np.int64)
        V16 = np.clip(np.round(32768 + 57344 * V), 0, 65535).astype(np.int64)
        r, g, b = ref.yuv2rgb((ly[Y16] - 4096) / 56064, (lc[U16] - 32768) / 57344, (lc[V16] - 32768) / 57344, 0.2126, 0.0722)
        rp = np.stack([r, g, b], axis=1)
    return np.clip(rp, 0, 1)


def gen(path):
    ramp = np.repeat(np.arange(65536, dtype=np.float64)[:, None], 3, axis=1)
    m709_to_2020 = np.linalg.inv(ref.P2020_709)
    colours = [(1, 0, 0), (0, 1, 0), (0, 0, 1), (0, 1, 1), (1, 0, 1), (1, 1, 0), (1, 1, 1),
               (0.62, 0.42, 0.33), (1, 0.5, 0.2), (0.2, 0.5, 1), (0.9, 0.1, 0.6), (0.1, 0.8, 0.3)]
    colours += [tuple(np.clip(m709_to_2020 @ np.array(c, dtype=float), 0, None)) for c in [(1, 0, 0), (0, 1, 0), (0, 0, 1)]]
    levels = np.geomspace(0.005, 4000.0, 96)
    chart = []
    for c in colours:
        c = np.array(c, dtype=float)
        c = c / c.max()
        for nits in levels:
            chart.append(np.round(pq_inv(c * nits / 10000.0) * 65535.0))
    codes = np.vstack([ramp, np.array(chart)]).astype(np.uint16)
    codes.tofile(path)
    print(f"wrote {codes.shape[0]} pixels ({len(ramp)} ramp + {len(chart)} chart) to {path}")


def check(path, out_dir):
    codes = np.fromfile(path, dtype=np.uint16).reshape(-1, 3)
    n_ramp = 65536
    ok = True
    print(f"reference: {SOURCE}")
    print(f"{'case':20s} {'set':6s} {'max|v16-ref|':>13s} {'mean':>8s} {'max|u8-ref|':>12s} {'mean':>8s} {'u8!=round(ref)':>15s}")
    for name, mode, ev, peak, look, transfer in CASES:
        ref = model(codes, mode, ev, peak, look, transfer) * 255.0
        v16 = np.fromfile(os.path.join(out_dir, name + ".u16"), dtype=np.uint16).reshape(-1, 3).astype(np.float64) * (255.0 / 65535.0)
        u8 = np.fromfile(os.path.join(out_dir, name + ".u8"), dtype=np.uint8).reshape(-1, 3).astype(np.float64)
        for label, sl in (("ramp", slice(0, n_ramp)), ("chart", slice(n_ramp, None))):
            e16 = np.abs(v16[sl] - ref[sl])
            e8 = np.abs(u8[sl] - ref[sl])
            mism = int(np.count_nonzero(u8[sl] != np.floor(ref[sl] + 0.5)))
            print(f"{name:20s} {label:6s} {e16.max():13.4f} {e16.mean():8.5f} {e8.max():12.4f} {e8.mean():8.5f} {mism:15d}")
            if e8.max() > 1.0 or e16.mean() >= 0.1:
                ok = False
    print("REFERENCE OK" if ok else "REFERENCE FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) >= 3 and sys.argv[1] == "gen":
        gen(sys.argv[2])
    elif len(sys.argv) >= 4 and sys.argv[1] == "check":
        sys.exit(check(sys.argv[2], sys.argv[3]))
    else:
        print(__doc__)
        sys.exit(2)
