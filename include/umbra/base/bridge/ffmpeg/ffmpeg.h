// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to FFmpeg, the libraries that encode umbra's movies.
// include/umbra/base/bridge/ffmpeg/movie.h says what a movie is, and how the
// bridge writes one. This file sets FFmpeg up for the process.
//
// What umbra uses. Two of FFmpeg's libraries do the work. libavcodec compresses
// the pictures, with libaom, the reference encoder of the AV1 format.
// libavformat puts the result in an MP4 file. Both stand on a third, libavutil
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
//
// License. FFmpeg is LGPL-2.1-or-later, the one copyleft library umbra links.
// umbra links the three as shared libraries, so a user may replace them with a
// build of their own. Their build leaves out the options that would make them
// GPL or unredistributable.

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::ffmpeg {

// Initializes FFmpeg for the process. FFmpeg's messages, and the libaom
// messages it relays, go to umbra's log as the ffmpeg component. Initialize
// logs FFmpeg's version, license and configure options at debug. Call it once
// at startup, after diagnostic::SetLogSink. It cannot fail. It returns
// std::expected as the other bridges' Initialize functions do.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::base::bridge::ffmpeg

UMBRA_ASSUME_NONNULL_END
