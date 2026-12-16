"""SDR colour-tag tests for the zscale SDR normalisation.

Driven by tests/run_sdr_tag_tests.sh (which builds tests/sdr_tag_data/capture.exe and puts ffmpeg + the DLLs on PATH).

 (a) every tag combination opens through the whole pipeline (Demuxer -> Decoder -> Filterer -> Converter) without a graph error
 (b) grey ramp: max |diff| <= 1 code against the same ramp tagged BT.709 (passthrough path: codes shown untouched)
 (c) saturated patches vs a float reference: Y'CbCr(stream matrix) -> R'G'B' -> linear (BT.1886, gamma 2.4) -> source primaries to BT.709 3x3
     -> inverse 2.4; max error <= 1 code, measured on the 16-bit output (out-of-gamut patches excluded) (and the 8-bit dither-off output against the rounded reference, also 1 code)

usage: python sdr_tag_tests.py <data_dir> <capture.exe>
"""
import os
import subprocess
import sys

import numpy as np

DATA = sys.argv[1]
CAPTURE = sys.argv[2]
os.makedirs(DATA, exist_ok=True)

SIZES = {"480": (720, 480), "576": (720, 576), "720": (1280, 720)}

# primaries chromaticities (xy of R, G, B) and the shared D65 white
PRIMARIES = {
    "bt709": ((0.640, 0.330), (0.300, 0.600), (0.150, 0.060)),
    "smpte170m": ((0.630, 0.340), (0.310, 0.595), (0.155, 0.070)),
    "bt470bg": ((0.640, 0.330), (0.290, 0.600), (0.150, 0.060)),
    "bt2020": ((0.708, 0.292), (0.170, 0.797), (0.131, 0.046)),
}
D65 = (0.3127, 0.3290)
KR_KB = {"bt709": (0.2126, 0.0722), "smpte170m": (0.299, 0.114), "bt470bg": (0.299, 0.114), "bt2020nc": (0.2627, 0.0593)}

# R'G'B' patches (0..255): saturated primaries and secondaries (kept off the 0/255 edges, so that the 8-bit Y'CbCr rounding stays inside R'G'B'),
# skin-like tones, muted colours and a grey. Each clip stores them as limited-range 8-bit Y'CbCr 4:4:4 with the matrix of its own tag.
RGB_PATCHES = [(235, 30, 30), (30, 225, 40), (30, 40, 235), (235, 225, 30), (30, 225, 230), (235, 40, 225), (200, 130, 100), (190, 190, 190), (60, 120, 160), (150, 110, 80)]
PATCH_W = 64
PATCHES = []  # filled per clip by encode_patches()
TOL_GAMUT = 0.002  # linear BT.709 light outside [-tol, 1 + tol] is out of gamut: clipping differs between zimg (unclamped float) and the reference


def encode_patches(matrix):
    kr, kb = KR_KB[matrix]
    out = []
    for rgb in RGB_PATCHES:
        r, g, b = [c / 255.0 for c in rgb]
        y = kr * r + (1 - kr - kb) * g + kb * b
        cb = (b - y) / (2 * (1 - kb))
        cr = (r - y) / (2 * (1 - kr))
        out.append((int(round(16 + 219 * y)), int(round(128 + 224 * cb)), int(round(128 + 224 * cr))))
    return out


def rgb_to_xyz(prim):
    (xr, yr), (xg, yg), (xb, yb) = prim
    cols = np.array([[xr / yr, 1.0, (1 - xr - yr) / yr], [xg / yg, 1.0, (1 - xg - yg) / yg], [xb / yb, 1.0, (1 - xb - yb) / yb]]).T
    xw, yw = D65
    white = np.array([xw / yw, 1.0, (1 - xw - yw) / yw])
    s = np.linalg.solve(cols, white)
    return cols * s


def gamut_matrix(src):
    return np.linalg.inv(rgb_to_xyz(PRIMARIES["bt709"])) @ rgb_to_xyz(PRIMARIES[src])


def reference(ycc, matrix, primaries):
    """float reference for one limited-range Y'CbCr triple, returns R'G'B' on the 0..255 scale"""
    kr, kb = KR_KB[matrix]
    y = (ycc[0] - 16.0) / 219.0
    cb = (ycc[1] - 128.0) / 224.0
    cr = (ycc[2] - 128.0) / 224.0
    r = y + 2 * (1 - kr) * cr
    b = y + 2 * (1 - kb) * cb
    g = (y - kr * r - kb * b) / (1 - kr - kb)
    rgb = np.clip(np.array([r, g, b]), 0.0, 1.0)
    lin = rgb ** 2.4
    lin = np.clip(gamut_matrix(primaries) @ lin, 0.0, 1.0)
    return (lin ** (1 / 2.4)) * 255.0


def in_gamut(ycc, matrix, primaries):
    kr, kb = KR_KB[matrix]
    y = (ycc[0] - 16.0) / 219.0
    cb = (ycc[1] - 128.0) / 224.0
    cr = (ycc[2] - 128.0) / 224.0
    r = y + 2 * (1 - kr) * cr
    b = y + 2 * (1 - kb) * cb
    g = (y - kr * r - kb * b) / (1 - kr - kb)
    rgb = np.array([r, g, b])
    if rgb.min() < 0 or rgb.max() > 1:
        return False
    lin = gamut_matrix(primaries) @ (rgb ** 2.4)
    return lin.min() >= -TOL_GAMUT and lin.max() <= 1 + TOL_GAMUT


def run(cmd):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def make_clip(name, w, h, matrix, prim, trc, patches):
    path = os.path.join(DATA, name + ".mkv")
    if patches:
        # one patch per 64-pixel column; the geq expressions select the patch from X
        def sel(idx):
            expr = str(PATCHES[-1][idx])
            for i in range(len(PATCHES) - 2, -1, -1):
                expr = "if(lt(X,%d),%d,%s)" % ((i + 1) * PATCH_W, PATCHES[i][idx], expr)
            return expr
        src = "nullsrc=s=%dx%d:r=1,format=yuv444p,geq=lum='%s':cb='%s':cr='%s'" % (w, h, sel(0), sel(1), sel(2))
    else:
        src = "nullsrc=s=%dx%d:r=1,format=yuv420p,geq=lum='16+(X/W)*219':cb=128:cr=128" % (w, h)
    tags = "setparams=colorspace=%s:color_primaries=%s:color_trc=%s:range=tv" % (matrix, prim, trc)
    r = run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", src + "," + tags, "-frames:v", "2", "-c:v", "libx264", "-qp", "0", path])
    if r.returncode != 0:
        print("clip generation failed:", name, r.stdout)
        sys.exit(2)
    return path


def capture(clip, bits, dither):
    out = clip[:-4] + "_b%d_d%d.raw" % (bits, dither)
    r = run([CAPTURE, clip, out, "1", str(bits), str(dither), "mobius"])
    return r.returncode, r.stdout, out


def load(out, w, h, bits):
    if bits == 8:
        return np.fromfile(out, dtype=np.uint8).reshape(h, w, 3).astype(np.float64)
    return np.fromfile(out, dtype="<u2").reshape(h, w, 3).astype(np.float64) / 257.0  # 16-bit full scale (65535 = code 255)


failures = 0


def fail(msg):
    global failures
    failures += 1
    print("FAIL", msg)


# ---------------------------------------------------------------- (a)+(b): grey ramps over the tag matrix
ramp_cases = []
for size in ("576", "720"):
    for m in ("bt709", "smpte170m", "bt470bg", "bt2020nc", "fcc", "smpte240m", "unknown"):
        ramp_cases.append((size, m, "unknown", "unknown"))
for size in ("480", "576"):
    for p in ("bt709", "smpte170m", "bt470bg", "bt2020", "unknown"):
        ramp_cases.append((size, "smpte170m", p, "smpte170m"))
    for t in ("bt709", "smpte170m", "bt470bg", "bt470m", "bt2020-10", "bt2020-12", "iec61966-2-1", "unknown"):
        ramp_cases.append((size, "smpte170m", "smpte170m", t))
        ramp_cases.append((size, "bt470bg", "bt470bg", t))
ramp_cases += [("720", "bt2020nc", "bt2020", "bt2020-10"), ("720", "bt2020nc", "bt2020", "bt2020-12"), ("576", "bt470bg", "bt470bg", "bt470bg"), ("576", "smpte170m", "bt470bg", "bt470m"),
               ("720", "smpte170m", "smpte170m", "smpte170m"), ("720", "bt709", "smpte170m", "bt709"), ("480", "unknown", "smpte170m", "unknown"), ("576", "unknown", "bt470bg", "unknown")]
ramp_cases = list(dict.fromkeys(ramp_cases))

ref_ramps = {}
for size, (w, h) in SIZES.items():
    clip = make_clip("ramp_%s_bt709_bt709_bt709" % size, w, h, "bt709", "bt709", "bt709", False)
    rc, log, out = capture(clip, 8, 0)
    if rc != 0:
        fail("reference ramp %s did not open: %s" % (size, log.strip()[-200:]))
        sys.exit(1)
    ref_ramps[size] = load(out, w, h, 8)

worst_ramp = 0.0
print("== (a)/(b) grey ramps: %d tag combinations" % len(ramp_cases))
for size, m, p, t in ramp_cases:
    w, h = SIZES[size]
    name = "ramp_%s_%s_%s_%s" % (size, m, p, t)
    clip = make_clip(name, w, h, m, p, t, False)
    rc, log, out = capture(clip, 8, 0)
    if rc != 0 or "no path between colorspaces" in log or "error:" in log:
        fail("%s: pipeline error (rc=%d): %s" % (name, rc, log.strip()[-300:]))
        continue
    d = np.abs(load(out, w, h, 8) - ref_ramps[size]).max()
    worst_ramp = max(worst_ramp, d)
    if d > 1.0:
        fail("%s: ramp max |diff| vs BT.709 passthrough = %d codes" % (name, d))
print("worst ramp diff vs the BT.709 passthrough: %d code(s)" % worst_ramp)

# the default (dithered) 8-bit output of the normalised path must stay within one code of the passthrough too
worst_d1 = 0.0
for size, m, p, t in [("576", "smpte170m", "bt470bg", "smpte170m"), ("480", "smpte170m", "smpte170m", "smpte170m"), ("720", "bt2020nc", "bt2020", "bt2020-10"), ("576", "bt470bg", "bt470bg", "bt470m")]:
    w, h = SIZES[size]
    name = "ramp_%s_%s_%s_%s" % (size, m, p, t)
    rc, log, out = capture(os.path.join(DATA, name + ".mkv"), 8, 1)
    d = np.abs(load(out, w, h, 8) - ref_ramps[size]).max()
    worst_d1 = max(worst_d1, d)
    if rc != 0 or d > 1.0:
        fail("%s: dithered ramp max |diff| = %d codes" % (name, d))
print("worst dithered ramp diff vs the BT.709 passthrough: %d code(s)" % worst_d1)

# the committed 10-bit BT.601 clip (tagged smpte170m only: primaries and transfer unspecified) must open too
clip601 = os.path.join(os.path.dirname(DATA), "tone_data", "sdr10_601.mkv")
if os.path.exists(clip601):
    rc, log, out = capture(clip601, 8, 1)
    if rc != 0:
        fail("sdr10_601.mkv did not open: %s" % log.strip()[-200:])
    else:
        print("tone_data/sdr10_601.mkv (10-bit, smpte170m, other tags unspecified) opens")

# ---------------------------------------------------------------- (c): colour patches vs the float reference
colour_cases = [
    ("480", "smpte170m", "smpte170m", "smpte170m"),
    ("576", "smpte170m", "bt470bg", "smpte170m"),
    ("576", "bt470bg", "bt470bg", "bt470bg"),
    ("576", "smpte170m", "bt470bg", "bt470m"),
    ("576", "smpte170m", "unknown", "unknown"),  # 625-line: primaries filled with bt470bg
    ("480", "smpte170m", "unknown", "unknown"),  # 525-line: primaries filled with smpte170m
    ("720", "bt2020nc", "bt2020", "bt2020-10"),
    ("720", "bt2020nc", "unknown", "unknown"),
]
expected_primaries = {"unknown": None}
print("== (c) colour patches vs float reference: %d cases" % len(colour_cases))
worst16 = worst8 = 0.0
for size, m, p, t in colour_cases:
    w, h = SIZES[size]
    name = "patch_%s_%s_%s_%s" % (size, m, p, t)
    matrix_eff = "smpte170m" if m == "smpte170m" else m
    PATCHES[:] = encode_patches(matrix_eff)
    clip = make_clip(name, w, h, m, p, t, True)
    prim_eff = p
    if p == "unknown":
        prim_eff = "bt2020" if m == "bt2020nc" else ("bt470bg" if h == 576 else "smpte170m")
    rc16, log16, out16 = capture(clip, 10, 0)
    rc8, log8, out8 = capture(clip, 8, 0)
    if rc16 != 0 or rc8 != 0:
        fail("%s: pipeline error: %s" % (name, (log16 + log8).strip()[-300:]))
        continue
    img16 = load(out16, w, h, 10)
    img8 = load(out8, w, h, 8)
    e16 = e8 = 0.0
    checked = 0
    for i, ycc in enumerate(PATCHES):
        if not in_gamut(ycc, matrix_eff, prim_eff):
            print("  (patch %d %s is outside the BT.709 gamut for %s/%s: not strictly checked)" % (i, RGB_PATCHES[i], matrix_eff, prim_eff))
            continue
        checked += 1
        ref = reference(ycc, matrix_eff, prim_eff)
        cx = i * PATCH_W + PATCH_W // 2
        cy = h // 2
        got16 = img16[cy, cx]
        got8 = img8[cy, cx]
        e16 = max(e16, np.abs(got16 - ref).max())
        e8 = max(e8, np.abs(got8 - np.round(ref)).max())  # integer output vs the rounded float reference
    worst16, worst8 = max(worst16, e16), max(worst8, e8)
    status = "ok"
    if e16 > 1.0 or e8 > 1.0:
        fail("%s: colour error 16-bit %.3f, 8-bit %.3f codes" % (name, e16, e8))
        status = "FAIL"
    print("%-40s %d patches: 16-bit max err %.3f  8-bit max err %.3f  %s" % (name, checked, e16, e8, status))
print("worst colour error: %.3f code (16-bit output), %.3f code (8-bit, dither off)" % (worst16, worst8))

print("SDR TAG TESTS PASSED" if failures == 0 else "SDR TAG TESTS FAILED (%d)" % failures)
sys.exit(0 if failures == 0 else 1)
