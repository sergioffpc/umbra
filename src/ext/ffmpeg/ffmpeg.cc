// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How FFmpeg is initialized for the process.
//
// 1. FFmpeg's level is set from the ffmpeg component's threshold, so that
//    it formats no message umbra would drop, and its log callback is
//    replaced with one that writes each message into umbra's log.
// 2. The versions of FFmpeg and of its three libraries, their license and
//    the options FFmpeg was configured with are logged at debug: the
//    license and the options show what was loaded, which a user may have
//    replaced.

#include "umbra/ext/ffmpeg/ffmpeg.h"

// FFmpeg's headers are C, without C++ guards of their own.
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/log.h>
#include <libavutil/version.h>
}

#include <array>
#include <cstdarg>
#include <expected>
#include <format>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::ext::ffmpeg {
namespace {

using ::umbra::core::LogComponent;
using ::umbra::core::LogLevel;

// The bits of an FFmpeg level that hold the level; those above hold a
// color for FFmpeg's own terminal output.
constexpr unsigned kLevelMask = 0xffU;

// The longest line of FFmpeg's that the log keeps, in bytes, with its
// prefix; a longer one is cut.
constexpr int kLineCapacity = 1024;

// umbra's level for a message of FFmpeg's `level`: its errors and warnings
// are umbra's, and its info, verbose and debug messages, details of its
// work, are debug.
LogLevel LevelOf(int level) {
  if (level <= AV_LOG_ERROR) {
    return LogLevel::kError;
  }
  if (level <= AV_LOG_WARNING) {
    return LogLevel::kWarning;
  }
  if (level <= AV_LOG_DEBUG) {
    return LogLevel::kDebug;
  }
  return LogLevel::kTrace;
}

// FFmpeg's level for the ffmpeg component's threshold: the least severe
// messages FFmpeg formats at all.
int FfmpegLevel() {
  if (core::IsLogEnabled(LogComponent::kFfmpeg, LogLevel::kTrace)) {
    return AV_LOG_TRACE;
  }
  if (core::IsLogEnabled(LogComponent::kFfmpeg, LogLevel::kDebug)) {
    return AV_LOG_DEBUG;
  }
  return AV_LOG_WARNING;
}

// FFmpeg's log callback, called from any thread, libaom's included: formats
// the message as FFmpeg would print it, after the name of the context it
// comes from ("[libaom-av1 @ 0x…]"), and logs it without its newline.
void LogFromFfmpeg(void* const context, int level, const char* const format,
                   va_list arguments) {
  const LogLevel umbra_level =
      LevelOf(static_cast<int>(static_cast<unsigned>(level) & kLevelMask));
  if (!core::IsLogEnabled(LogComponent::kFfmpeg, umbra_level)) {
    return;
  }
  // Whether the next message starts a line, which FFmpeg prefixes: a
  // message may end mid-line, and the next one on this thread continue it.
  thread_local int print_prefix = 1;
  std::array<char, kLineCapacity> line{};
  if (av_log_format_line2(context, level, format, arguments, line.data(),
                          kLineCapacity, &print_prefix) < 0) {
    return;
  }
  std::string_view text(line.data());
  while (text.ends_with('\n')) {
    text.remove_suffix(1);
  }
  if (!text.empty()) {
    core::Log(umbra_level, LogComponent::kFfmpeg, text);
  }
}

// "<major>.<minor>.<micro>" of one of FFmpeg's libraries' versions.
std::string VersionOf(unsigned version) {
  return std::format("{}.{}.{}", AV_VERSION_MAJOR(version),
                     AV_VERSION_MINOR(version), AV_VERSION_MICRO(version));
}

}  // namespace

std::expected<void, core::Error> Initialize() {
  av_log_set_level(FfmpegLevel());
  av_log_set_callback(LogFromFfmpeg);
  UMBRA_LOG_DEBUG(kFfmpeg,
                  "FFmpeg {}: libavcodec {}, libavformat {}, libavutil {}; {}",
                  av_version_info(), VersionOf(avcodec_version()),
                  VersionOf(avformat_version()), VersionOf(avutil_version()),
                  avcodec_license());
  UMBRA_LOG_DEBUG(kFfmpeg, "FFmpeg configured with {}",
                  avcodec_configuration());
  return {};
}

}  // namespace umbra::ext::ffmpeg
