// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenImageIO, which reads and writes umbra's images: it runs
// on the oneTBB pool (docs/adr/0001-onetbb-thread-pool.md), with OpenEXR's own
// thread pool off. It writes the render products as OpenEXR files, and
// reads them back to encode a movie of them.
//
// OpenEXR stores scene-linear values as they are, unclamped, in half
// (16-bit) or full (32-bit) floats, so a render product keeps the radiance
// of its pixels (the flux a ray carries per unit projected area and solid
// angle, in W/(m²·sr); see src/delegate/light.h) however bright; umbra's color
// values are ACEScg (see include/umbra/ext/ocio/ocio.h). Its display window is
// the whole image, from (0, 0) to the resolution; its data window, the region
// holding pixels, may be smaller, offset, or larger (see
// include/umbra/device/image.h). OpenEXR keeps a file's channels sorted by
// name, whatever order they are written in, so a file does not record the
// order of its layers: OpenImageIO reads them back layer by layer, the
// layers sorted by name, and a layer's R, G, B and A in that order. A
// multipart OpenEXR file holds several such images, its parts, each with a
// header of its own: a run's checkpoint is one
// (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). The bridge also
// digests bytes and files with OpenImageIO's SHA-1, which a stage's identity
// takes of its layers and its color config
// (include/umbra/render/stage_identity.h).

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

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::oiio {

// Initializes OpenImageIO for the process: parallel loops on oneTBB, no
// OpenEXR thread pool, and its version logged at debug. Call it once at
// startup, after core::SetLogSink. Fails with kUnavailable when
// OpenImageIO rejects a setting.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// The type of a channel in a file.
enum class ChannelFormat : std::uint8_t {
  // 16-bit float: 11 bits of precision, up to 65504; enough for color.
  kHalf,
  // 32-bit float: for values that need its precision or range (depth,
  // positions).
  kFloat,
};

// A layer of an OpenEXR file: channels named "<layer>.<channel>", each of
// one format.
struct ExrLayer {
  // The layer's name, the prefix of its channels' ("color").
  std::string_view name;
  // The names of its channels, after the layer's ("R", "G", ...).
  std::span<const std::string_view> channels;
  // The format its channels are stored in; the pixels are given as floats
  // either way.
  ChannelFormat format = ChannelFormat::kHalf;
  // Its values: as many per pixel as it has channels, over the data window,
  // the pixels row by row from its top left.
  std::span<const float> pixels;
};

// A rational number, numerator / denominator, as OpenEXR stores one: a
// rate such as 24000/1001 frames per second, which no float holds exactly.
struct ExrRational {
  // Its sign is the number's; the denominator carries none.
  std::int32_t numerator = 0;
  // Above 0.
  std::uint32_t denominator = 1;
};

// A single-part scanline OpenEXR file, as WriteExr writes it.
struct ExrImage {
  // The path of the file to write.
  std::string_view file;
  // The display window: from (0, 0) to the resolution, width then height.
  std::array<std::int32_t, 2> resolution{};
  // The data window: its top left pixel, and its width and height.
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // Its layers, in the order their channels are handed to OpenEXR, which
  // stores them sorted by name.
  std::span<const ExrLayer> layers;
  // worldToCamera and worldToNDC, row-major for row vectors: the camera
  // that rendered it, from world space to camera space and to normalized
  // device coordinates (see include/umbra/math/transform.h).
  std::array<float, 16> world_to_camera{};
  std::array<float, 16> world_to_ndc{};
  // The width of a pixel over its height, as displayed.
  float pixel_aspect_ratio = 1.0F;
  // Its chromaticities attribute, which says what its R, G and B mean: the
  // CIE x and y of their primaries, then of their white; none to write none.
  std::optional<std::array<float, 8>> chromaticities;
  // What wrote it: its software attribute.
  std::string_view software;
  // Its USD time code, written as its frame attribute; none at the default
  // time.
  std::optional<double> time_code;
  // Its framesPerSecond attribute, OpenEXR's standard rate of a sequence of
  // frames, in frames per second; none to write none.
  std::optional<ExrRational> frames_per_second;
};

// How WriteExr compresses a file's pixels, as OpenImageIO names it: ZIP,
// lossless, deflating 16 scanlines at a time.
inline constexpr std::string_view kExrCompression = "zip";

// What WriteExr wrote.
struct ExrWritten {
  // The file's size on disk, in bytes, once it has replaced the old one.
  std::uint64_t bytes = 0;
  // Its channels, of every layer.
  std::uint64_t channels = 0;
};

// Writes `image`, compressed as kExrCompression says, with its layers in
// order: into a file named after it with .tmp appended, in its directory,
// created with its missing parents, which then replaces it. Fails with
// kUnavailable when it cannot, the file left as it was, and with kInternal
// when a layer does not hold a value per channel per pixel.
[[nodiscard]] std::expected<ExrWritten, core::Error> WriteExr(
    const ExrImage& image);

// What ReadExrHeader reads of an OpenEXR file: its windows, its layers and
// the attributes of a frame of a sequence.
struct ExrHeader {
  // The display window: its top left pixel, and its width and height.
  std::array<std::int32_t, 2> display_origin{};
  std::array<std::int32_t, 2> display_size{};
  // The data window: its top left pixel, and its width and height.
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // The width of a pixel over its height, as displayed.
  float pixel_aspect_ratio = 1.0F;
  // The layers, the prefixes of its channels before their last dot, in the
  // order of their first channel, sorted by name as OpenEXR keeps them; a
  // channel without a dot is in the layer "".
  std::vector<std::string> layers;
  // Its USD time code, read from its frame attribute, if it has one.
  std::optional<double> time_code;
  // Its framesPerSecond attribute, if it has one.
  std::optional<ExrRational> frames_per_second;
};

// Reads the header of the OpenEXR file `file`, its first part, without its
// pixels. Fails with kNotFound when it does not exist, and kUnavailable when
// it cannot be read or is not an OpenEXR file.
[[nodiscard]] std::expected<ExrHeader, core::Error> ReadExrHeader(
    std::string_view file);

// The R, G and B channels of `layer` of the OpenEXR file `file`, its first
// part, over its data window, as floats: three per pixel, the pixels row by
// row from the top left. Fails with kInvalidArgument when the layer lacks
// one of them, and kUnavailable when the file cannot be read.
[[nodiscard]] std::expected<std::vector<float>, core::Error> ReadExrRgb(
    std::string_view file, std::string_view layer);

// An attribute of a part's header: a string, an integer or a double.
struct ExrAttribute {
  // Its name ("umbra:passes").
  std::string_view name;
  // Its value.
  std::variant<std::string_view, std::int32_t, double> value;
};

// One part of a multipart OpenEXR file, as WriteMultipartExr writes it:
// float32 channels over its data window.
struct ExrPart {
  // Its name, unique in the file: the "name" of its header.
  std::string_view name;
  // Its display window and its data window, as ExrImage's.
  std::array<std::int32_t, 2> resolution{};
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // Its layers, in the order their channels are written; their formats
  // are ignored, as every channel is float32.
  std::span<const ExrLayer> layers;
  // The other attributes of its header.
  std::span<const ExrAttribute> attributes;
};

// Writes `parts`, at least one, as the parts of one OpenEXR file at
// `file`, in their order, compressed as kExrCompression says: into a file
// named after it with .tmp appended, in its directory, created with its
// missing parents, which is flushed to the disk, then renamed over `file`,
// so that a crash leaves either the old file or the new one whole. The
// file is OpenEXR whatever its name. Fails with kUnavailable when it
// cannot, the file left as it was, and with kInternal when no part is given
// or a layer does not hold a value per channel per pixel.
[[nodiscard]] std::expected<ExrWritten, core::Error> WriteMultipartExr(
    std::string_view file, std::span<const ExrPart> parts);

// An attribute of a part's header as ReadMultipartExr reads it: a string,
// an integer or a double, which it owns.
struct ExrReadAttribute {
  // Its name ("umbra:passes").
  std::string name;
  // Its value: the floats of a float, a vector or a matrix in theirs, a
  // matrix row after row.
  std::variant<std::string, std::int32_t, double, std::vector<float>> value;
};

// One part of a multipart OpenEXR file, as ReadMultipartExr reads it back:
// its channels, as floats, over its data window.
struct ExrReadPart {
  // Its name: the "name" of its header.
  std::string name;
  // Its display window's size, and its data window: its top left pixel,
  // its width and its height.
  std::array<std::int32_t, 2> resolution{};
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // Its channels' names, in their order ("color.R").
  std::vector<std::string> channels;
  // Its pixels, every channel of a pixel together, in the order of
  // `channels`, the pixels row by row from the top left of the data window.
  std::vector<float> pixels;
  // The attributes of its header that are strings, integers, doubles or
  // made of floats, in no particular order.
  std::vector<ExrReadAttribute> attributes;
};

// Reads every part of the OpenEXR file `file`, as floats, in the order of
// the file, whatever its name. Fails with kNotFound when it does not exist,
// and kUnavailable when it cannot be read or is not an OpenEXR file.
[[nodiscard]] std::expected<std::vector<ExrReadPart>, core::Error>
ReadMultipartExr(std::string_view file);

// The SHA-1 digest of `bytes`, as 40 hex digits. SHA-1 is broken against
// a forger, not against chance: two contents that differ by accident do
// not share a digest.
[[nodiscard]] std::string Sha1(std::span<const std::byte> bytes);

// The SHA-1 digest of the contents of the file at `path`, as Sha1 gives
// it, read a megabyte at a time. Fails with kUnavailable when it cannot be
// read.
[[nodiscard]] std::expected<std::string, core::Error> Sha1OfFile(
    std::string_view path);

}  // namespace umbra::ext::oiio

UMBRA_ASSUME_NONNULL_END
