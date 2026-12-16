"""RGB accuracy tests: Y'CbCr -> R'G'B' (16-bit) against a float64 reference, and the 16 -> 8-bit quantiser rounding.

Driven by tests/run_rgb_accuracy_tests.sh (builds tests/rgb_convert.exe, puts ffmpeg + DLLs on PATH).

 python rgb_accuracy_tests.py report <data_dir> <rgb_convert.exe> [modes]   max / mean error tables (modes: comma list of PATHS keys)
 python rgb_accuracy_tests.py check  <data_dir> <rgb_convert.exe>           the pass/fail checks (exit 1 on failure)

Reference: 16-bit R'G'B' = clip(matrix(Y'CbCr)) * 65535, white = 65535 (limited range: black = 16 << (n - 8), Y span 219 << (n - 8),
C span 224 << (n - 8); full range: Y span and C span (1 << n) - 1, chroma centre 1 << (n - 1)).
"""
import os
import subprocess
import sys

import numpy as np

MODE = sys.argv[1]
DATA = sys.argv[2]
TOOL = sys.argv[3]
os.makedirs(DATA, exist_ok=True)

KR_KB = {"bt709": (0.2126, 0.0722), "smpte170m": (0.299, 0.114), "bt2020nc": (0.2627, 0.0593)}
PATCH_W = 32
ROWS = 16
EDGE = 6  # columns next to a patch border that chroma upsampling can touch

FORMATS = {  # pix_fmt -> (bits, chroma subsampling)
    "yuv420p10le": (10, "420"),
    "yuv420p12le": (12, "420"),
    "yuv444p10le": (10, "444"),
    "yuv420p": (8, "420"),
    "yuv420p9le": (9, "420"),
    "yuv420p14le": (14, "420"),
    "yuv420p16le": (16, "420"),
}

PATHS = {
    "sws-accurate": "sws bicubic/accurate",
    "sws-bilinear": "sws bilinear",
    "conv-rgb48": "converter rgb48 accurate",
    "conv-rgb48-fast": "converter rgb48 fast",
    "zscale": "zscale normalisation",
}

# 16-bit codes (half an 8-bit step is 128.5). Measured worst case 3.1 (swscale before the fix: 255), zscale 0.5.
THRESH_GREY = 8.0
THRESH_COLOR = 8.0


def run(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def ranges(bits, limited):
    s = bits - 8
    if limited:
        return {"black": 16 << s, "yspan": 219 << s, "mid": 128 << s, "cspan": 224 << s, "ymax": 235 << s}
    return {"black": 0, "yspan": (1 << bits) - 1, "mid": 1 << (bits - 1), "cspan": (1 << bits) - 1, "ymax": (1 << bits) - 1}


def reference(ycc, bits, limited, matrix):
    """ycc: (N, 3) integer codes -> (N, 3) float64 R'G'B' on the 16-bit scale (0..65535), clipped"""
    kr, kb = KR_KB[matrix]
    r = ranges(bits, limited)
    y = (ycc[:, 0] - r["black"]) / r["yspan"]
    cb = (ycc[:, 1] - r["mid"]) / r["cspan"]
    cr = (ycc[:, 2] - r["mid"]) / r["cspan"]
    red = y + 2 * (1 - kr) * cr
    blue = y + 2 * (1 - kb) * cb
    green = (y - kr * red - kb * blue) / (1 - kr - kb)
    return np.clip(np.stack([red, green, blue], axis=1) * 65535.0, 0, 65535)


def grey_patches(bits, limited):
    r = ranges(bits, limited)
    step = 1 if bits <= 10 else 4
    ys = list(range(r["black"], r["ymax"] + 1, step))
    if ys[-1] != r["ymax"]:
        ys.append(r["ymax"])
    return np.array([[y, r["mid"], r["mid"]] for y in ys], dtype=np.int64)


def color_patches(bits, limited, matrix, count=1500):
    """saturated primaries / secondaries plus random Y'CbCr triples whose R'G'B' stay inside [0, 1] (no clipping ambiguity)"""
    rng = np.random.RandomState(12345)
    r = ranges(bits, limited)
    kr, kb = KR_KB[matrix]
    out = []
    for c in [(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 0), (0, 1, 1), (1, 0, 1), (0.8, 0.5, 0.2), (0.03, 0.6, 0.9)]:
        y = kr * c[0] + (1 - kr - kb) * c[1] + kb * c[2]
        cb = (c[2] - y) / (2 * (1 - kb))
        cr = (c[0] - y) / (2 * (1 - kr))
        out.append((int(round(r["black"] + y * r["yspan"])), int(round(r["mid"] + cb * r["cspan"])), int(round(r["mid"] + cr * r["cspan"]))))
    while len(out) < count:
        yv, cbv, crv = rng.uniform(0, 1), rng.uniform(-0.5, 0.5), rng.uniform(-0.5, 0.5)
        red = yv + 2 * (1 - kr) * crv
        blue = yv + 2 * (1 - kb) * cbv
        green = (yv - kr * red - kb * blue) / (1 - kr - kb)
        if min(red, green, blue) < 0.002 or max(red, green, blue) > 0.998:
            continue
        out.append((int(round(r["black"] + yv * r["yspan"])), int(round(r["mid"] + cbv * r["cspan"])), int(round(r["mid"] + crv * r["cspan"]))))
    return np.clip(np.array(out, dtype=np.int64), 0, (1 << bits) - 1)


def write_yuv(path, patches, bits, sub):
    """one frame, one 32-pixel column per patch, ROWS rows; planes tightly packed little-endian"""
    w = len(patches) * PATCH_W
    dt = "<u2" if bits > 8 else np.uint8
    cw = PATCH_W // 2 if sub == "420" else PATCH_W
    ch = ROWS // 2 if sub == "420" else ROWS
    y = np.repeat(patches[:, 0], PATCH_W)[None, :].repeat(ROWS, axis=0).astype(dt)
    cb = np.repeat(patches[:, 1], cw)[None, :].repeat(ch, axis=0).astype(dt)
    cr = np.repeat(patches[:, 2], cw)[None, :].repeat(ch, axis=0).astype(dt)
    with open(path, "wb") as f:
        f.write(y.tobytes())
        f.write(cb.tobytes())
        f.write(cr.tobytes())
    return w, ROWS


def convert(yuv, fmt, w, h, matrix, rng, mode, out, bench=0):
    cmd = [TOOL, yuv, fmt, str(w), str(h), matrix, rng, mode, out]
    if bench:
        cmd.append(str(bench))
    r = run(cmd)
    if r.returncode != 0:
        print("rgb_convert failed:", " ".join(cmd), r.stdout)
        sys.exit(2)
    return r.stdout


def zscale_convert(yuv, fmt, w, h, matrix, rng, out):
    """the SDR normalisation chain of VideoFilterer for a BT.709-primaries / BT.709-transfer source with a non-709 matrix (matrix + range only)"""
    tags = "setparams=colorspace=%s:color_primaries=bt709:color_trc=bt709:range=%s" % (matrix, rng)
    z = "zscale=tin=bt709:p=bt709:t=bt709:r=full,format=gbrp16le,format=rgb48le"
    r = run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "rawvideo", "-pix_fmt", fmt, "-s", "%dx%d" % (w, h), "-i", yuv, "-vf", tags + "," + z, "-f", "rawvideo", "-pix_fmt", "rgb48le", out])
    if r.returncode != 0:
        print("ffmpeg zscale failed:", r.stdout)
        sys.exit(2)


def patch_interior(path, dtype, n, h):
    a = np.fromfile(path, dtype=dtype).reshape(h, n * PATCH_W, 3).astype(np.float64)
    a = a.reshape(h, n, PATCH_W, 3)[:, :, EDGE:PATCH_W - EDGE, :]
    return a[h // 2 - 2: h // 2 + 2]  # skip the first / last rows (vertical chroma edge)


def load_rgb48(path, n, h):
    return patch_interior(path, "<u2", n, h).mean(axis=(0, 2))


failures = 0


def check(cond, msg):
    global failures
    if not cond:
        failures += 1
        print("FAIL", msg)


def stats(tag, got, ref, grey):
    err = got - ref
    line = "  %-26s max|e|=%7.1f mean|e|=%7.1f mean e=%+7.1f" % (tag, np.abs(err).max(), np.abs(err).mean(), err.mean())
    if grey:
        line += "   white %.0f (ref %.0f)  black %.0f (ref %.0f)" % (got[-1].mean(), ref[-1].mean(), got[0].mean(), ref[0].mean())
    print(line)
    return np.abs(err).max()


def accuracy(modes, fmts, enforce):
    """enforce: modes that must stay within the thresholds (the fast flag set is not enforced for 8-bit sources, see yuv_to_rgb48_contrast)"""
    for fmt in fmts:
        bits, sub = FORMATS[fmt]
        for matrix in ("bt709", "smpte170m", "bt2020nc"):
            for rng in ("tv", "pc"):
                for kind in ("grey", "color"):
                    limited = rng == "tv"
                    patches = grey_patches(bits, limited) if kind == "grey" else color_patches(bits, limited, matrix)
                    ref = reference(patches, bits, limited, matrix)
                    yuv = os.path.join(DATA, "in.yuv")
                    w, h = write_yuv(yuv, patches, bits, sub)
                    print("== %s %s %s %s (%d patches)" % (fmt, matrix, rng, kind, len(patches)))
                    for mode in modes:
                        out = os.path.join(DATA, "out.raw")
                        if mode == "zscale":
                            zscale_convert(yuv, fmt, w, h, matrix, rng, out)
                        else:
                            convert(yuv, fmt, w, h, matrix, rng, mode, out)
                        mx = stats(PATHS[mode], load_rgb48(out, len(patches), h), ref, kind == "grey")
                        if enforce and mode in enforce and not (mode == "conv-rgb48-fast" and bits == 8):
                            lim = THRESH_GREY if kind == "grey" else THRESH_COLOR
                            check(mx <= lim, "%s %s %s %s %s: max error %.1f > %.0f" % (mode, fmt, matrix, rng, kind, mx, lim))


def rounding_tests(nodither_mode="conv-rgb24-nodither"):
    """Issue 1: no-dither 16 -> 8-bit rounding. RGB48LE source (what the SDR normalisation hands over) with every 16-bit value, dither off:
    out == (v * 255 + 32767) / 65535 exactly. Also 10-bit YUV sources: the 8-bit result is within 1 code of the rounded float reference with no bias."""
    # every 16-bit value in all three channels (offset per channel so that R, G, B differ): 65536 values over 2 x 32768 pixels
    vals = np.arange(65536, dtype=np.uint32)
    w, h = 1024, 64  # 65536 pixels
    rgb = np.stack([vals, (vals + 21845) & 0xFFFF, (vals + 43690) & 0xFFFF], axis=1).astype("<u2").reshape(h, w, 3)
    path = os.path.join(DATA, "rgb48.raw")
    rgb.tofile(path)
    out = os.path.join(DATA, "rgb24.raw")
    convert(path, "rgb48le", w, h, "bt709", "pc", nodither_mode, out)
    got = np.fromfile(out, dtype=np.uint8).reshape(h, w, 3).astype(np.int64)
    want = (rgb.astype(np.int64) * 255 + 32767) // 65535
    bad = int((got != want).sum())
    print("nodither rgb48 -> rgb24: %d of %d samples differ from (v*255+32767)/65535" % (bad, got.size))
    check(bad == 0, "no-dither RGB48 -> RGB24 is not the exact rounded quantisation (%d samples)" % bad)

    # dither on: the result stays within 1 code of the rounded value
    convert(path, "rgb48le", w, h, "bt709", "pc", "conv-rgb24-dither", out)
    gotd = np.fromfile(out, dtype=np.uint8).reshape(h, w, 3).astype(np.int64)
    exact = rgb.astype(np.float64) * 255.0 / 65535.0
    print("dither rgb48 -> rgb24: max |out - exact| = %.3f" % np.abs(gotd - exact).max())
    check(np.abs(gotd - exact).max() < 1.0 + 1e-9, "dither output more than 1 code from the exact value")

    # high-bit-depth YUV source, dither off, vs the rounded float reference
    for fmt in ("yuv420p10le", "yuv420p12le"):
        bits, sub = FORMATS[fmt]
        for rng in ("tv", "pc"):
            limited = rng == "tv"
            patches = grey_patches(bits, limited)
            ref = reference(patches, bits, limited, "bt709")
            yuv = os.path.join(DATA, "in.yuv")
            pw, ph = write_yuv(yuv, patches, bits, sub)
            convert(yuv, fmt, pw, ph, "bt709", rng, nodither_mode, out)
            g = patch_interior(out, np.uint8, len(patches), ph).mean(axis=(0, 2))
            exact8 = ref * 255.0 / 65535.0
            err = g - exact8
            print("nodither %s %s grey ramp -> rgb24: max|e|=%.3f mean e=%+.3f (8-bit codes)" % (fmt, rng, np.abs(err).max(), err.mean()))
            check(np.abs(err).max() <= 1.0, "no-dither %s %s: error above 1 code" % (fmt, rng))
            check(abs(err.mean()) <= 0.06, "no-dither %s %s: biased by %+.3f codes" % (fmt, rng, err.mean()))
            top_ok = g[-1].min() >= 254.5
            check(top_ok, "no-dither %s %s: ramp end at %s, expected 255" % (fmt, rng, g[-1]))

    # 8-bit source: untouched direct sws path (dither / rounding never apply); it must still produce a sensible, monotonic ramp ending at 255 (full) / 255 (limited)
    patches = grey_patches(8, True)
    yuv = os.path.join(DATA, "in.yuv")
    pw, ph = write_yuv(yuv, patches, 8, "420")
    convert(yuv, "yuv420p", pw, ph, "bt709", "tv", "conv-rgb24-nodither", out)
    g = patch_interior(out, np.uint8, len(patches), ph).mean(axis=(0, 2))
    check(np.abs(g - reference(patches, 8, True, "bt709") * 255.0 / 65535.0).max() <= 1.0, "8-bit direct path off by more than 1 code")


def agreement_tests():
    """Issue 2c: a grey ramp passed through (BT.709 matrix, sws path) and normalised (BT.601 matrix, zscale) gives the same RGB48 (within 64)
    and the same 8-bit output (within 1 code). Grey is matrix independent, so both are the same picture."""
    for fmt in ("yuv420p10le",):
        bits, sub = FORMATS[fmt]
        for rng in ("tv", "pc"):
            limited = rng == "tv"
            patches = grey_patches(bits, limited)
            yuv = os.path.join(DATA, "in.yuv")
            w, h = write_yuv(yuv, patches, bits, sub)
            n = len(patches)
            pas = os.path.join(DATA, "pass.raw")
            nor = os.path.join(DATA, "norm.raw")
            convert(yuv, fmt, w, h, "bt709", rng, "conv-rgb48", pas)
            zscale_convert(yuv, fmt, w, h, "smpte170m", rng, nor)
            a, b = load_rgb48(pas, n, h), load_rgb48(nor, n, h)
            d = np.abs(a - b).max()
            print("agreement %s %s: passthrough vs normalised RGB48 max diff %.1f (16-bit codes)" % (fmt, rng, d))
            check(d <= 64.0, "passthrough vs normalised RGB48 differ by %.1f > 64" % d)
            for dither in ("conv-rgb24-nodither", "conv-rgb24-dither"):
                o1, o2 = os.path.join(DATA, "pass24.raw"), os.path.join(DATA, "norm24.raw")
                convert(yuv, fmt, w, h, "bt709", rng, dither, o1)
                # the normalised path hands RGB48 to the converter: feed the zscale output back in as an rgb48le source
                convert(nor, "rgb48le", w, h, "bt709", "pc", dither, o2)
                x1 = patch_interior(o1, np.uint8, n, h).mean(axis=(0, 2))
                x2 = patch_interior(o2, np.uint8, n, h).mean(axis=(0, 2))
                d8 = np.abs(x1 - x2).max()
                print("agreement %s %s %s: 8-bit max diff %.2f" % (fmt, rng, dither, d8))
                check(d8 <= 1.0, "%s %s %s: 8-bit passthrough vs normalised differ by %.2f" % (fmt, rng, dither, d8))


if MODE == "report":
    modes = sys.argv[4].split(",") if len(sys.argv) > 4 else list(PATHS)
    fmts = sys.argv[5].split(",") if len(sys.argv) > 5 else ["yuv420p10le", "yuv444p10le", "yuv420p12le"]
    accuracy(modes, fmts, None)
elif MODE == "check":
    accuracy(["conv-rgb48", "conv-rgb48-fast", "zscale"], ["yuv420p", "yuv420p10le", "yuv444p10le", "yuv420p12le", "yuv420p14le", "yuv420p16le"], {"conv-rgb48", "conv-rgb48-fast", "zscale"})
    rounding_tests()
    agreement_tests()
    print("ALL RGB ACCURACY CHECKS PASSED" if failures == 0 else "RGB ACCURACY CHECKS FAILED: %d" % failures)
    sys.exit(1 if failures else 0)
elif MODE == "legacy":  # the rounding measurements against bare swscale (the old --no-dither path): shows the truncation
    rounding_tests("sws-rgb24")
elif MODE == "bench":  # ms per 4K frame of the converter on a 10-bit source (sws-* = bare swscale, the cost before the fix)
    w, h = 3840, 2160
    rng = np.random.RandomState(1)
    yv = rng.randint(64, 941, size=(h, w)).astype("<u2")
    cv = rng.randint(200, 800, size=(h // 2, w // 2)).astype("<u2")
    yuv = os.path.join(DATA, "4k.yuv")
    with open(yuv, "wb") as f:
        f.write(yv.tobytes())
        f.write(cv.tobytes())
        f.write(cv.tobytes())
    for mode in ("sws-accurate", "sws-bilinear", "sws-rgb24", "conv-rgb48", "conv-rgb48-fast", "conv-rgb24-dither", "conv-rgb24-nodither"):
        print(convert(yuv, "yuv420p10le", w, h, "bt709", "tv", mode, os.path.join(DATA, "bench.raw"), 40).strip())
    os.remove(yuv)
