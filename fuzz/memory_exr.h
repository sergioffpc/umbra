// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One file in memory, behind four functions of the OpenImageIO bridge. A
// checkpoint is written and read through those four, WriteMultipartExr,
// ReadMultipartExr, ReadMultipartHeaders and ReadFirstPartHeader
// (include/umbra/base/bridge/oiio/oiio.h). memory_exr.cc defines them instead
// of the bridge. So the fuzz targets link neither OpenImageIO nor OpenEXR.
// OSS-Fuzz fuzzes OpenEXR's own decoding.
//
// What umbra parses of a checkpoint starts where the bridge ends, at the
// parts of the file. The parts hold attributes, windows, channels and
// pixels, which any OpenEXR file may hold.
//
// The layout. The file's bytes are its parts, in order. Integers and floats
// are little-endian. A text is its size (2 bytes), then its characters:
//
//   the count of parts (1 byte), then for each part
//     its name, a text
//     its resolution, data origin and data size, 6 int32
//     the count of channels (1 byte), and the name of each, a text
//     the count of attributes (1 byte), and for each its name, a text, the
//       kind of its value (1 byte: an AttributeKind), and its value: a text,
//       an int32, a double, or a count (1 byte) of floats
//     its pixels, a float per channel of each pixel of the data window
//
// Bytes may end early, or describe what no OpenEXR file holds, such as a
// data window of no pixel. Such bytes read as a file that is not OpenEXR
// does: as an error.

#pragma once

#include <cstddef>
#include <span>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fuzz {

// Makes `bytes` the file that base::bridge::oiio::ReadMultipartExr reads,
// whatever path it is given.
void SetExrFile(std::span<const std::byte> bytes);

// The bytes of the file, as SetExrFile or base::bridge::oiio::WriteMultipartExr
// left them. They hold until the next call of either.
[[nodiscard]] std::span<const std::byte> ExrFile();

}  // namespace umbra::fuzz

UMBRA_ASSUME_NONNULL_END
