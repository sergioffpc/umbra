// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to FFmpeg, which encodes umbra's movies: libavcodec drives
// libaom, the reference encoder of AV1, and libavformat writes the MP4
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). This header
// sets FFmpeg up for the process; what a movie is, and how one is written,
// is in include/umbra/ext/ffmpeg/movie.h.
//
// FFmpeg is LGPL-2.1-or-later, the one copyleft library umbra links. umbra
// links it as shared libraries, libavcodec, libavformat and libavutil, built
// without the options that would make them GPL or unredistributable, so
// that a user may replace them with a build of their own.

#ifndef UMBRA_EXT_FFMPEG_FFMPEG_H_
#define UMBRA_EXT_FFMPEG_FFMPEG_H_

#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::ffmpeg {

// Initializes FFmpeg for the process: its messages, and libaom's that it
// relays, go to umbra's log as the ffmpeg component, and its version, its
// license and the options it was configured with are logged at debug. Call
// it once at startup, after core::ConfigureLogging. It cannot fail; it
// returns std::expected as the other bridges' Initialize do.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::ext::ffmpeg

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_FFMPEG_FFMPEG_H_
