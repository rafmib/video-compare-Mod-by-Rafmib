#include "hw_accel_auto.h"

#include <cstdio>
#include <cstring>

namespace {

int g_failures = 0;

void expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

}  // namespace

int main() {
  expect(is_auto_hw_accel_name("auto"), "auto is recognised");
  expect(is_auto_hw_accel_name("AUTO"), "AUTO is recognised");
  expect(is_auto_hw_accel_name("Auto"), "Auto is recognised");
  expect(!is_auto_hw_accel_name(""), "empty is not auto");
  expect(!is_auto_hw_accel_name("none"), "none is not auto");
  expect(!is_auto_hw_accel_name("autos"), "autos is not auto");
  expect(!is_auto_hw_accel_name("cuda"), "cuda is not auto");

  expect(is_none_hw_accel_name("none"), "none is recognised");
  expect(is_none_hw_accel_name("NONE"), "NONE is recognised");
  expect(is_none_hw_accel_name("None"), "None is recognised");
  expect(!is_none_hw_accel_name(""), "empty is not none");
  expect(!is_none_hw_accel_name("auto"), "auto is not none");
  expect(!is_none_hw_accel_name("nonex"), "nonex is not none");
  expect(!is_none_hw_accel_name("cuda"), "cuda is not none");

  expect(std::strcmp(default_hw_accel_spec(), "auto") == 0, "the default hwaccel spec is auto");
  {
    std::string spec = "NONE";
    normalize_none_hw_accel_spec(spec);
    expect(spec.empty(), "none becomes the empty (software) spec");
    spec = "none:0";
    normalize_none_hw_accel_spec(spec);
    expect(spec.empty(), "none with a device part becomes the empty spec");
    spec = "auto";
    normalize_none_hw_accel_spec(spec);
    expect(spec == "auto", "auto is kept");
    spec = "cuda:1";
    normalize_none_hw_accel_spec(spec);
    expect(spec == "cuda:1", "cuda:1 is kept");
    spec = "";
    normalize_none_hw_accel_spec(spec);
    expect(spec.empty(), "empty stays empty");
  }

  const auto candidates = auto_hw_accel_candidates();
  expect(!candidates.empty(), "the platform has at least one candidate");
  for (const char* name : candidates) {
    expect(name != nullptr && name[0] != '\0' && std::strcmp(name, "auto") != 0 && std::strcmp(name, "none") != 0, "candidates are real hwaccel names");
  }
#if defined(_WIN32)
  expect(candidates.size() == 1 && std::strcmp(candidates[0], "d3d11va") == 0, "Windows tries d3d11va");
#elif defined(__APPLE__)
  expect(candidates.size() == 1 && std::strcmp(candidates[0], "videotoolbox") == 0, "macOS tries videotoolbox");
#else
  expect(candidates.size() == 2 && std::strcmp(candidates[0], "vaapi") == 0 && std::strcmp(candidates[1], "cuda") == 0, "Linux tries vaapi then cuda");
#endif

  {
    // Typical HEVC offer on Windows: hardware formats first, then the software format of the stream.
    const AVPixelFormat offer_420[] = {AV_PIX_FMT_D3D11VA_VLD, AV_PIX_FMT_D3D11, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE};
    const DecoderPixelFormatChoice hw = choose_decoder_pixel_format(offer_420, AV_PIX_FMT_D3D11);
    expect(hw.hw_offered && hw.format == AV_PIX_FMT_D3D11, "the offered hardware format is chosen");

    // The hwaccel for this stream does not exist: only the software format is left (also what ff_get_format sends after a failed hwaccel init).
    const AVPixelFormat offer_sw_only[] = {AV_PIX_FMT_YUV422P10LE, AV_PIX_FMT_NONE};
    const DecoderPixelFormatChoice sw = choose_decoder_pixel_format(offer_sw_only, AV_PIX_FMT_D3D11);
    expect(!sw.hw_offered && sw.format == AV_PIX_FMT_YUV422P10LE, "no hardware format offered: software format, flagged");

    // The hardware format is gone but another hardware format we hold no device for is still in front of the software one.
    const AVPixelFormat offer_other_hw[] = {AV_PIX_FMT_DXVA2_VLD, AV_PIX_FMT_YUV444P10LE, AV_PIX_FMT_NONE};
    const DecoderPixelFormatChoice other = choose_decoder_pixel_format(offer_other_hw, AV_PIX_FMT_D3D11);
    expect(!other.hw_offered && other.format == AV_PIX_FMT_YUV444P10LE, "a foreign hardware format is skipped for the first software format");

    // Several software formats: the first one wins, like the default.
    const AVPixelFormat offer_two_sw[] = {AV_PIX_FMT_YUV420P12LE, AV_PIX_FMT_YUV420P10LE, AV_PIX_FMT_NONE};
    expect(choose_decoder_pixel_format(offer_two_sw, AV_PIX_FMT_D3D11).format == AV_PIX_FMT_YUV420P12LE, "first software format wins");

    // Only hardware formats, none ours: the first entry, flagged.
    const AVPixelFormat offer_only_hw[] = {AV_PIX_FMT_DXVA2_VLD, AV_PIX_FMT_NONE};
    const DecoderPixelFormatChoice only_hw = choose_decoder_pixel_format(offer_only_hw, AV_PIX_FMT_D3D11);
    expect(!only_hw.hw_offered && only_hw.format == AV_PIX_FMT_DXVA2_VLD, "only foreign hardware formats: first entry, flagged");

    // Explicit hwaccel with a format that is not the one the device was configured for behaves like the default.
    expect(!choose_decoder_pixel_format(offer_420, AV_PIX_FMT_NONE).hw_offered, "no hardware format configured: never flagged as offered");
    expect(choose_decoder_pixel_format(offer_420, AV_PIX_FMT_NONE).format == AV_PIX_FMT_YUV420P10LE, "no hardware format configured: first software format");

    // Degenerate lists.
    const AVPixelFormat empty_offer[] = {AV_PIX_FMT_NONE};
    expect(choose_decoder_pixel_format(empty_offer, AV_PIX_FMT_D3D11).format == AV_PIX_FMT_NONE, "empty offer gives AV_PIX_FMT_NONE");
    expect(choose_decoder_pixel_format(nullptr, AV_PIX_FMT_D3D11).format == AV_PIX_FMT_NONE, "null offer gives AV_PIX_FMT_NONE");
  }

  if (g_failures != 0) {
    return 1;
  }
  std::puts("hw_accel_auto: all checks passed");
  return 0;
}
