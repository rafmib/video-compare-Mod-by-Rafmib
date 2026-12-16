// Pipeline capture harness: Demuxer -> VideoDecoder -> VideoFilterer -> FormatConverter, exactly like one side of the app
// (same sws flags as determine_sws_flags(false), same untagged/auto filters), and writes the converted frames as raw bytes.
// Used by tests/run_tone_tests.sh for the SDR non-regression (c) and the HDR side-data identity (b) checks.
//
// usage: tone_pipeline_capture <input> <output.raw> <frames> <bits 8|10> <dither 0|1> [tone off|mobius|bt2390] [exposure_ev] [peak_nits]
#define SDL_MAIN_HANDLED
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include "demuxer.h"
#include "format_converter.h"
#include "video_decoder.h"
#include "video_filter_context.h"
#include "video_filterer.h"
#ifndef OLD_FILTERER_API
#include "tone_map.h"
#endif
extern "C" {
#include <libavutil/imgutils.h>
}

int main(int argc, char** argv) {
  if (argc < 6) {
    std::fprintf(stderr, "usage: %s <input> <output.raw> <frames> <bits 8|10> <dither 0|1> [tone] [exposure_ev] [peak_nits]\n", argv[0]);
    return 2;
  }
  const std::string input = argv[1];
  FILE* out = std::fopen(argv[2], "wb");
  if (out == nullptr) {
    return 2;
  }
  const int frames = std::atoi(argv[3]);
  const bool ten_bit = std::atoi(argv[4]) == 10;
  const bool dither_enabled = std::atoi(argv[5]) != 0;

  try {
    Demuxer demuxer(LEFT, "", input, nullptr, nullptr);
    VideoDecoder decoder(LEFT, "", "", demuxer.video_codec_parameters(), UNSET_PEAK_LUMINANCE, nullptr, nullptr);
    VideoFilterContext context;
    context.add(LEFT, &demuxer, &decoder, "");
#ifdef OLD_FILTERER_API
    VideoFilterer filterer(LEFT, &demuxer, &decoder, ToneMapping::Auto, ToneCurve::Mobius, ToneEngine::Simple, LibplaceboToneMap::Mobius, false, false, 1.0F, "", "", "", "", "", &context, false);
    const int flags = SWS_BICUBIC | SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND;
    std::unique_ptr<FormatConverter> converter;
#else
    auto tone_state = std::make_shared<ToneMapState>();
    ToneSettings settings = tone_state->get();
    if (argc > 6) {
      if (!parse_tone_mode(argv[6], &settings.mode)) {
        std::fprintf(stderr, "bad tone mode\n");
        return 2;
      }
    }
    if (argc > 7) {
      settings.exposure_ev = std::atof(argv[7]);
    }
    if (argc > 8) {
      settings.peak_nits = std::atof(argv[8]);
    }
    tone_state->set(settings);
    VideoFilterer filterer(LEFT, &demuxer, &decoder, tone_state, "", "", "", "", "", &context, false);
    const int flags = SWS_BICUBIC | SWS_FULL_CHR_H_INT | SWS_ACCURATE_RND;
    std::unique_ptr<FormatConverter> converter;
#endif

    AVPacket* packet = av_packet_alloc();
    AVFrame* decoded = av_frame_alloc();
    AVFrame* filtered = av_frame_alloc();
    int written = 0;
    bool eof = false;

    auto drain_filter = [&]() {
      while (written < frames && filterer.receive(filtered)) {
        const int w = filtered->width, h = filtered->height;
        const AVPixelFormat dst_fmt = ten_bit ? AV_PIX_FMT_RGB48LE : AV_PIX_FMT_RGB24;
        if (!converter) {
#ifdef OLD_FILTERER_API
          converter = std::make_unique<FormatConverter>(w, h, w, h, static_cast<AVPixelFormat>(filtered->format), dst_fmt, filtered->colorspace, filtered->color_range, ConversionFit::Stretch, LEFT, flags, dither_enabled);
#else
          converter = std::make_unique<FormatConverter>(w, h, w, h, static_cast<AVPixelFormat>(filtered->format), dst_fmt, filtered->colorspace, filtered->color_range, ConversionFit::Stretch, LEFT, flags, dither_enabled, tone_state);
#endif
        }
        AVFrame* dst = av_frame_alloc();
        dst->format = dst_fmt;
        dst->width = w;
        dst->height = h;
        av_frame_get_buffer(dst, 64);
        (*converter)(filtered, dst);
        const int row_bytes = w * (ten_bit ? 6 : 3);
        for (int y = 0; y < h; y++) {
          std::fwrite(dst->data[0] + static_cast<size_t>(y) * dst->linesize[0], 1, row_bytes, out);
        }
        av_frame_free(&dst);
        av_frame_unref(filtered);
        written++;
      }
    };

    auto drain_decoder = [&]() {
      while (written < frames && decoder.receive(decoded, &demuxer)) {
        filterer.send(decoded);
        av_frame_unref(decoded);
        drain_filter();
      }
    };

    while (written < frames && !eof) {
      if (!demuxer(*packet)) {
        eof = true;
        decoder.send(nullptr);
        drain_decoder();
        filterer.send(nullptr);
        drain_filter();
        break;
      }
      if (packet->stream_index == demuxer.video_stream_index()) {
        decoder.send(packet);
        drain_decoder();
      }
      av_packet_unref(packet);
    }
    std::fclose(out);
    std::printf("frames=%d\n", written);
    av_packet_free(&packet);
    av_frame_free(&decoded);
    av_frame_free(&filtered);
    return written > 0 ? 0 : 1;
  } catch (const std::exception& e) {
    std::fprintf(stderr, "error: %s\n", e.what());
    return 1;
  }
}
