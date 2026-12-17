#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "decoded_pts.h"

static int failures = 0;

static void expect_i64(const char* label, const int64_t got, const int64_t expected) {
  if (got != expected) {
    std::fprintf(stderr, "FAIL %s: expected %lld, got %lld\n", label, static_cast<long long>(expected), static_cast<long long>(got));
    failures++;
    return;
  }
  std::printf("PASS %s -> %lld\n", label, static_cast<long long>(got));
}

// Presentation time of frame k at 24000/1001 in a 1 ms time base, rounded to nearest like a Matroska muxer.
static int64_t mkv_pts_24p(const int64_t k) {
  return (k * 1001 * 2 + 24) / 48;
}

struct GopResult {
  int64_t worst_error;
  int64_t frames_off;
};

// Replays the decoder's timestamp choice over one GOP: the keyframe keeps its timestamp, later frames are resolved
// against previous timestamp + packet duration (always 42 ms here, the rounded 1001/24 ms the muxer writes).
static GopResult replay_gop(const int64_t first_frame, const int frames, const bool legacy) {
  constexpr int64_t packet_duration = 42;
  int64_t next_pts = AV_NOPTS_VALUE;
  GopResult result{0, 0};
  for (int i = 0; i < frames; ++i) {
    const int64_t decoded = mkv_pts_24p(first_frame + i);
    const bool is_key = i == 0;
    int64_t pts;
    if (legacy) {
      pts = (is_key || next_pts == AV_NOPTS_VALUE || (next_pts + 1) == decoded) ? decoded : next_pts;
    } else {
      pts = decoded_pts::resolve(is_key, decoded, next_pts, packet_duration);
    }
    const int64_t error = std::llabs(pts - decoded);
    result.worst_error = error > result.worst_error ? error : result.worst_error;
    // a frame counts as misplaced when its timestamp is nearer to another frame's slot than to its own
    if (error * 2 > 41) {
      result.frames_off++;
    }
    next_pts = pts + packet_duration;
  }
  return result;
}

int main() {
  // A 240-frame GOP of a 24000/1001 Matroska encode: the timestamps the decoder hands out must stay the stream's.
  const GopResult fixed = replay_gop(0, 240, false);
  expect_i64("mkv 24000/1001 GOP of 240: worst timestamp error (ms)", fixed.worst_error, 0);
  expect_i64("mkv 24000/1001 GOP of 240: frames placed on another frame's slot", fixed.frames_off, 0);

  // Same GOP starting mid-film (frame 23610, the start of a sample cut from a longer source).
  const GopResult fixed_mid = replay_gop(23610, 240, false);
  expect_i64("mkv GOP from frame 23610: worst timestamp error (ms)", fixed_mid.worst_error, 0);

  // The former rule (only +1 accepted) drifted by 0.29 ms per frame: guard the replay itself.
  const GopResult legacy = replay_gop(0, 240, true);
  if (legacy.worst_error <= 41 || legacy.frames_off == 0) {
    std::fprintf(stderr, "FAIL legacy replay should drift past a frame (worst %lld ms)\n", static_cast<long long>(legacy.worst_error));
    failures++;
  } else {
    std::printf("PASS legacy replay drifts (worst %lld ms, %lld frames misplaced)\n", static_cast<long long>(legacy.worst_error), static_cast<long long>(legacy.frames_off));
  }

  // Rounding by one unit on either side keeps the decoded timestamp.
  expect_i64("decoded one unit after the extrapolation", decoded_pts::resolve(false, 1001, 1000, 42), 1001);
  expect_i64("decoded one unit before the extrapolation", decoded_pts::resolve(false, 999, 1000, 42), 999);
  expect_i64("decoded equal to the extrapolation", decoded_pts::resolve(false, 1000, 1000, 42), 1000);

  // Anything further away is treated as a broken timestamp: the extrapolation wins, as before.
  expect_i64("decoded two units before the extrapolation", decoded_pts::resolve(false, 998, 1000, 42), 1000);
  expect_i64("decoded far ahead of the extrapolation", decoded_pts::resolve(false, 5000, 1000, 42), 1000);
  expect_i64("decoded repeated (broken stream)", decoded_pts::resolve(false, 0, 3600, 42), 3600);

  // Time bases counted in frames (one unit per frame): one unit early would repeat the previous timestamp, so it is
  // still treated as broken; an unknown duration keeps the former rule as well.
  expect_i64("one unit early with a one-unit frame duration", decoded_pts::resolve(false, 9, 10, 1), 10);
  expect_i64("one unit early with an unknown frame duration", decoded_pts::resolve(false, 999, 1000, 0), 1000);
  expect_i64("one unit late with a one-unit frame duration", decoded_pts::resolve(false, 11, 10, 1), 11);

  // Keyframes, trusted timestamps and the first frame after a flush keep the decoded timestamp.
  expect_i64("decoded state forced", decoded_pts::resolve(true, 5000, 1000, 42), 5000);
  expect_i64("no extrapolation yet", decoded_pts::resolve(false, 5000, AV_NOPTS_VALUE, 42), 5000);

  // An exact time base (90 kHz, 3754 ticks per 24000/1001 frame) is unchanged.
  int64_t next = AV_NOPTS_VALUE;
  int64_t worst = 0;
  for (int i = 0; i < 240; ++i) {
    const int64_t decoded = 3754LL * i;
    const int64_t pts = decoded_pts::resolve(i == 0, decoded, next, 3754);
    worst = std::llabs(pts - decoded) > worst ? std::llabs(pts - decoded) : worst;
    next = pts + 3754;
  }
  expect_i64("90 kHz GOP: worst timestamp error (ticks)", worst, 0);

  if (failures != 0) {
    std::fprintf(stderr, "%d test(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  std::puts("All decoded pts tests passed");
  return EXIT_SUCCESS;
}
