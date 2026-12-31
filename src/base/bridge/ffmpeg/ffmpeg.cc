// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How Initialize sets FFmpeg up for the process.
//
// 1. Initialize sets FFmpeg's log level from the ffmpeg component's threshold.
//    FFmpeg then formats no message that umbra would drop. Initialize also
//    replaces the function that FFmpeg logs through with one that writes each
//    message into umbra's log.
// 2. Initialize logs at debug the versions of FFmpeg and its three libraries,
//    their license, and the options FFmpeg was built with. A user may replace
//    the libraries, and these lines show which build the process loaded.

#include "umbra/base/bridge/ffmpeg/ffmpeg.h"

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

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::ffmpeg {
namespace {

using ::umbra::base::diagnostic::LogComponent;
using ::umbra::base::diagnostic::LogLevel;

// The bits of an FFmpeg level that hold the level. The bits above hold a
// color for FFmpeg's own terminal output.
constexpr unsigned kLevelMask = 0xffU;

// The longest line of FFmpeg's that the log keeps, in bytes, prefix
// included. The log cuts a longer line.
constexpr int kLineCapacity = 1024;

// umbra's level for a message of FFmpeg's `level`. FFmpeg's errors and
// warnings keep their level. Its info, verbose and debug messages detail its
// work, and become debug. Its trace messages stay trace.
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

// FFmpeg's level for the ffmpeg component's threshold. FFmpeg formats no
// message less severe than this level.
int FfmpegLevel() {
  if (diagnostic::IsLogEnabled(LogComponent::kFfmpeg, LogLevel::kTrace)) {
    return AV_LOG_TRACE;
  }
  if (diagnostic::IsLogEnabled(LogComponent::kFfmpeg, LogLevel::kDebug)) {
    return AV_LOG_DEBUG;
  }
  return AV_LOG_WARNING;
}

// FFmpeg's log callback. Any thread may call it, libaom's included. It
// formats the message as FFmpeg would print it, after the name of the
// context it comes from ("[libaom-av1 @ 0x…]"). Then it logs the message
// without its trailing newlines.
void LogFromFfmpeg(void* const context, int level, const char* const format,
                   va_list arguments) {
  const LogLevel umbra_level =
      LevelOf(static_cast<int>(static_cast<unsigned>(level) & kLevelMask));
  if (!diagnostic::IsLogEnabled(LogComponent::kFfmpeg, umbra_level)) {
    return;
  }
  // Whether the next message starts a line, which FFmpeg prefixes. A
  // message may end mid-line, and the next one on this thread continues it.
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
    diagnostic::Log(umbra_level, LogComponent::kFfmpeg, text);
  }
}

// The version of one of FFmpeg's libraries, as "<major>.<minor>.<micro>".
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

}  // namespace umbra::base::bridge::ffmpeg
