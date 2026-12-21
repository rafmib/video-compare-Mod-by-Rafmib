#pragma once
#include <cctype>
#include <string>
#include <vector>

extern "C" {
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

// "auto" hardware decoding: the hwaccel types tried in order, per platform. The first one the codec supports and whose device can be created is used;
// when none works the stream is decoded in software.

// True when a --hwaccel type name (the part before any ':') asks for the automatic choice. Case-insensitive.
inline bool is_auto_hw_accel_name(const std::string& name) {
  static const char kAuto[] = "auto";
  if (name.size() != sizeof(kAuto) - 1) {
    return false;
  }
  for (size_t i = 0; i < name.size(); i++) {
    if (std::tolower(static_cast<unsigned char>(name[i])) != kAuto[i]) {
      return false;
    }
  }
  return true;
}

// True when a --hwaccel type name (the part before any ':') asks for software decoding ("none"). Case-insensitive.
inline bool is_none_hw_accel_name(const std::string& name) {
  static const char kNone[] = "none";
  if (name.size() != sizeof(kNone) - 1) {
    return false;
  }
  for (size_t i = 0; i < name.size(); i++) {
    if (std::tolower(static_cast<unsigned char>(name[i])) != kNone[i]) {
      return false;
    }
  }
  return true;
}

// The hwaccel spec used when no --hwaccel option is given.
inline const char* default_hw_accel_spec() {
  return "auto";
}

// Turns a parsed hwaccel spec ("type[:device]") that names "none" into the empty spec, which every decoder path reads as software decoding.
inline void normalize_none_hw_accel_spec(std::string& spec) {
  const size_t colon_pos = spec.find(':');
  if (is_none_hw_accel_name(colon_pos == std::string::npos ? spec : spec.substr(0, colon_pos))) {
    spec.clear();
  }
}

// Candidate hwaccel names for the platform this binary was built for (FFmpeg names, as accepted by --hwaccel).
inline std::vector<const char*> auto_hw_accel_candidates() {
#if defined(_WIN32)
  return {"d3d11va"};
#elif defined(__APPLE__)
  return {"videotoolbox"};
#else
  return {"vaapi", "cuda"};
#endif
}

// Outcome of the decoder's pixel format negotiation (the get_format callback).
struct DecoderPixelFormatChoice {
  AVPixelFormat format;  // what the callback returns
  bool hw_offered;       // the decoder offered the hardware format we hold a device for
};

// Picks the pixel format for a decoder that was given a hardware device. `offered` is the AV_PIX_FMT_NONE-terminated list from libavcodec, best first.
// The hardware format wins when it is offered. Otherwise this is the default choice of libavcodec: the first software format (a hardware accelerated format
// we hold no device for cannot be used), or the first entry when every entry is a hardware format. hw_offered == false means the decoder cannot use the
// hardware for this stream (profile, bit depth or chroma format not supported): FFmpeg then decodes in software, and on one thread when the decoder was
// opened for a hardware device.
inline DecoderPixelFormatChoice choose_decoder_pixel_format(const AVPixelFormat* offered, const AVPixelFormat hw_format) {
  if (offered == nullptr) {
    return {AV_PIX_FMT_NONE, false};
  }

  if (hw_format != AV_PIX_FMT_NONE) {
    for (const AVPixelFormat* fmt = offered; *fmt != AV_PIX_FMT_NONE; ++fmt) {
      if (*fmt == hw_format) {
        return {hw_format, true};
      }
    }
  }

  for (const AVPixelFormat* fmt = offered; *fmt != AV_PIX_FMT_NONE; ++fmt) {
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*fmt);
    if (desc != nullptr && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0) {
      return {*fmt, false};
    }
  }

  return {offered[0], false};
}
