// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenImageIO, which reads and writes umbra's images. It
// writes the render products as OpenEXR files. It reads them back to
// encode a movie of them. It also reads and writes a run's checkpoint.
// OpenImageIO runs its loops on the oneTBB pool
// (docs/adr/0001-onetbb-thread-pool.md), and OpenEXR's own thread pool is
// off.
//
// OpenEXR stores scene-linear values as they are, unclamped. A channel holds
// half (16-bit) or full (32-bit) floats. So a render product keeps the
// radiance of its pixels, however bright. Radiance is the flux a ray carries
// per unit projected area and solid angle, in W/(m²·sr); see
// include/umbra/render/frontend/delegate/light.h. umbra's color values are
// ACEScg; see include/umbra/base/bridge/ocio/ocio.h.
//
// An OpenEXR image has two windows:
//
// - the display window: the whole image, from (0, 0) to the resolution;
// - the data window: the region that holds pixels. It may be smaller than
//   the display window, offset from it, or larger. See
//   include/umbra/contract/product/image.h.
//
// OpenEXR keeps a file's channels sorted by name, whatever order they are
// written in. So a file does not record the order of its layers.
// OpenImageIO reads the layers back sorted by name. It reads a layer's R, G,
// B and A in that order.
//
// A multipart OpenEXR file holds several such images, its parts. Each part
// has a header of its own. A run's checkpoint is a multipart file
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).
//
// The bridge also digests bytes and files with OpenImageIO's SHA-1. A stage
// identity takes a digest of its layers and of its color config
// (include/umbra/contract/provenance/stage_identity.h).

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::oiio {

// Initializes OpenImageIO for the process. Its parallel loops run on oneTBB,
// OpenEXR has no thread pool, and its version is logged at debug. Call it
// once at startup, after diagnostic::SetLogSink. Fails with kUnavailable when
// OpenImageIO rejects a setting.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// The type of a channel in a file.
enum class ChannelFormat : std::uint8_t {
  // A 16-bit float: 11 bits of precision, and values up to 65504. It is
  // enough for color.
  kHalf,
  // A 32-bit float, for values that need its precision or range, such as
  // depth and positions.
  kFloat,
};

// A layer of an OpenEXR file: channels named "<layer>.<channel>", all of
// one format.
struct ExrLayer {
  // The prefix of the names of its channels ("color").
  std::string_view name;
  // The names of its channels, after the layer's name ("R", "G", ...).
  std::span<const std::string_view> channels;
  // The format the file stores its channels in. The pixels are given as
  // floats either way.
  ChannelFormat format = ChannelFormat::kHalf;
  // Its values over the data window, one per channel per pixel. The pixels
  // run row by row from the window's top left.
  std::span<const float> pixels;
};

// A rational number, numerator / denominator, as OpenEXR stores one. It
// holds a rate such as 24000/1001 frames per second, which no float holds
// exactly.
struct ExrRational {
  // It carries the number's sign. The denominator carries none.
  std::int32_t numerator = 0;
  // Always above 0.
  std::uint32_t denominator = 1;
};

// A single-part scanline OpenEXR file, as WriteExr writes it.
struct ExrImage {
  // The path of the file to write.
  std::string_view file;
  // The display window, from (0, 0) to the resolution: width, then height.
  std::array<std::int32_t, 2> resolution{};
  // The data window: its top left pixel, and its width and height.
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // Its layers, in the order their channels are handed to OpenEXR. OpenEXR
  // stores the channels sorted by name.
  std::span<const ExrLayer> layers;
  // The worldToCamera and worldToNDC attributes: the camera that rendered
  // the image. They map world space to camera space and to normalized device
  // coordinates. Each is row-major, for row vectors; see
  // include/umbra/base/math/transform.h.
  std::array<float, 16> world_to_camera{};
  std::array<float, 16> world_to_ndc{};
  // The width of a pixel over its height, as displayed.
  float pixel_aspect_ratio = 1.0F;
  // Its chromaticities attribute, which says what its R, G and B mean. It
  // holds the CIE x and y of the three primaries, then of the white. None
  // writes no attribute.
  std::optional<std::array<float, 8>> chromaticities;
  // Its software attribute: the program that wrote it.
  std::string_view software;
  // Its USD time code, written as its frame attribute. None at the default
  // time.
  std::optional<quantity::TimeCode> time_code;
  // Its framesPerSecond attribute: OpenEXR's standard rate of a sequence of
  // frames. None writes no attribute.
  std::optional<ExrRational> frames_per_second;
};

// How WriteExr compresses a file's pixels, by OpenImageIO's name. ZIP is
// lossless, and deflates 16 scanlines at a time.
inline constexpr std::string_view kExrCompression = "zip";

// What WriteExr wrote.
struct ExrWritten {
  // The file's size on disk, in bytes, after it replaces the old file.
  std::uint64_t bytes = 0;
  // The number of channels, over every layer.
  std::uint64_t channels = 0;
};

// Writes `image`, its layers in order, compressed as kExrCompression says.
// It creates the file's missing parent directories. It writes a temporary
// file, the file's name with .tmp appended, then renames it over the file.
// Fails with kInternal when a layer does not hold a value per channel per
// pixel. Fails with kUnavailable when it cannot write, and then the file
// stays as it was.
[[nodiscard]] std::expected<ExrWritten, core::Error> WriteExr(
    const ExrImage& image);

// What ReadExrHeader reads of an OpenEXR file: its windows, its layers, and
// the attributes that place a frame in a sequence.
struct ExrHeader {
  // The display window: its top left pixel, and its width and height.
  std::array<std::int32_t, 2> display_origin{};
  std::array<std::int32_t, 2> display_size{};
  // The data window: its top left pixel, and its width and height.
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // The width of a pixel over its height, as displayed.
  float pixel_aspect_ratio = 1.0F;
  // Its layers: the prefixes of its channels' names, before the last dot.
  // A channel without a dot is in the layer "". The layers come in the order
  // of their first channel, so sorted by name, as OpenEXR keeps them.
  std::vector<std::string> layers;
  // Its USD time code, read from its frame attribute, if it has one.
  std::optional<quantity::TimeCode> time_code;
  // Its framesPerSecond attribute, if it has one with a denominator above 0.
  std::optional<ExrRational> frames_per_second;
};

// Reads the header of the first part of the OpenEXR file `file`, without
// its pixels. Fails with kNotFound when the file does not exist. Fails with
// kUnavailable when it cannot be read or is not an OpenEXR file.
[[nodiscard]] std::expected<ExrHeader, core::Error> ReadExrHeader(
    std::string_view file);

// Reads the R, G and B channels of `layer` in the first part of the
// OpenEXR file `file`. It gives three floats per pixel of the data window.
// The pixels run row by row from the top left. Fails with kInvalidArgument
// when the layer lacks one of the three channels. Fails with kUnavailable
// when the file does not exist or cannot be read.
[[nodiscard]] std::expected<std::vector<float>, core::Error> ReadExrRgb(
    std::string_view file, std::string_view layer);

// An attribute of a part's header: a string, an integer or a double.
struct ExrAttribute {
  // Its name ("umbra:passes").
  std::string_view name;
  // Its value, of the type the header stores.
  std::variant<std::string_view, std::int32_t, double> value;
};

// One part of a multipart OpenEXR file, as WriteMultipartExr writes it. Its
// channels are float32, over its data window.
struct ExrPart {
  // The "name" attribute of its header, unique in the file.
  std::string_view name;
  // Its display window and its data window, as ExrImage holds them.
  std::array<std::int32_t, 2> resolution{};
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // Its layers, in the order their channels are written. Their formats are
  // ignored, since every channel is float32.
  std::span<const ExrLayer> layers;
  // The other attributes of its header.
  std::span<const ExrAttribute> attributes;
};

// Writes `parts`, at least one, in order, as one OpenEXR file at `file`.
// The file is OpenEXR whatever its name, compressed as kExrCompression
// says. It creates the file's missing parent directories. It writes a
// temporary file, the file's name with .tmp appended, and flushes it to the
// disk. Then it renames the temporary file over `file`. So a crash leaves
// either the old file or the new one whole. Fails with kInternal when no
// part is given, or a layer does not hold a value per channel per pixel.
// Fails with kUnavailable when it cannot write, and then the file stays as
// it was.
[[nodiscard]] std::expected<ExrWritten, core::Error> WriteMultipartExr(
    std::string_view file, std::span<const ExrPart> parts);

// An attribute of a part's header as ReadMultipartExr reads it, which owns
// its name and value.
struct ExrReadAttribute {
  // Its name ("umbra:passes").
  std::string name;
  // Its value: a string, an integer, a double, or floats. A float, a vector
  // or a matrix gives its floats in order, a matrix row after row.
  std::variant<std::string, std::int32_t, double, std::vector<float>> value;
};

// One part of a multipart OpenEXR file, as ReadMultipartExr reads it back.
// Its channels are floats, over its data window.
struct ExrReadPart {
  // The "name" attribute of its header.
  std::string name;
  // The size of its display window. Then its data window: its top left
  // pixel, and its width and height.
  std::array<std::int32_t, 2> resolution{};
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // Its channels' names, in their order ("color.R").
  std::vector<std::string> channels;
  // Its pixels, with every channel of a pixel together, in the order of
  // `channels`. The pixels run row by row from the data window's top left.
  std::vector<float> pixels;
  // The attributes of its header that are strings, integers, doubles or
  // made of floats. They come in no particular order.
  std::vector<ExrReadAttribute> attributes;
};

// Reads every part of the OpenEXR file `file`, as floats, in the file's
// order. The file is read as OpenEXR whatever its name. Fails with kNotFound
// when the file does not exist. Fails with kUnavailable when it cannot be
// read or is not an OpenEXR file.
[[nodiscard]] std::expected<std::vector<ExrReadPart>, core::Error>
ReadMultipartExr(std::string_view file);

// The SHA-1 digest of `bytes`, as 40 hex digits. SHA-1 is broken against a
// forger, but not against chance. Two contents that differ by accident do
// not share a digest.
[[nodiscard]] std::string Sha1(std::span<const std::byte> bytes);

// The SHA-1 digest of the file at `path`, as Sha1 gives it. It reads the
// file 1 MiB at a time. Fails with kUnavailable when the file cannot be
// read.
[[nodiscard]] std::expected<std::string, core::Error> Sha1OfFile(
    std::string_view path);

}  // namespace umbra::base::bridge::oiio

UMBRA_ASSUME_NONNULL_END
