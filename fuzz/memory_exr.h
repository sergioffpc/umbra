// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// One file in memory behind the two functions of the OpenImageIO bridge that
// a checkpoint is written and read through, WriteMultipartExr and
// ReadMultipartExr (include/umbra/ext/oiio/oiio.h), which memory_exr.cc
// defines instead of the bridge: the fuzz targets link neither OpenImageIO
// nor OpenEXR, whose own decoding OSS-Fuzz fuzzes. What umbra parses of a
// checkpoint starts where the bridge ends, at the parts of the file: their
// attributes, windows, channels and pixels, which any OpenEXR file may hold.
//
// The file's bytes are its parts, in order, the integers and floats
// little-endian, a text its size (2 bytes) and its characters:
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
// Bytes that end early, or describe what no OpenEXR file holds (a data
// window of no pixel), read as a file that is not OpenEXR does: an error.

#pragma once

#include <cstddef>
#include <span>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fuzz {

// Makes `bytes` the file that ext::oiio::ReadMultipartExr reads, whatever
// the path it is given.
void SetExrFile(std::span<const std::byte> bytes);

// The bytes of the file, as SetExrFile or ext::oiio::WriteMultipartExr left
// them, until the next call of either.
[[nodiscard]] std::span<const std::byte> ExrFile();

}  // namespace umbra::fuzz

UMBRA_ASSUME_NONNULL_END
