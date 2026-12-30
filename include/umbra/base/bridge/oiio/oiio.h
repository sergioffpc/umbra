// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenImageIO, the library that reads and writes umbra's image
// files. This file owns how umbra writes a file so that a crash cannot spoil
// it.
//
// What umbra uses it for:
// - writing the images of a render, its render products, as OpenEXR files;
// - reading those files back, to encode a movie of them;
// - adding a layer to such a file, the denoised color of `umbra denoise`, with
//   the rest of the file as it was;
// - writing and reading a run's checkpoint, the file from which a stopped
//   render goes on (docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md);
// - digests of files and bytes, with OpenImageIO's SHA-1. A digest is a short
//   number computed from a content, and tells whether two contents are the
//   same. The stage identity compares the files of a scene and its color config
//   by them (include/umbra/contract/stage_identity/stage_identity.h).
//
// What the bridge adds. It returns OpenImageIO's errors and exceptions as
// errors. It has OpenImageIO run its loops on the oneTBB pool that all of umbra
// shares (docs/adr/0001-onetbb-thread-pool.md), or on the calling thread where
// OpenImageIO has no oneTBB loop, such as the conversion of pixels to or from
// a file's format. The pools that OpenImageIO and OpenEXR would start beside
// it have no thread.
//
// OpenEXR. OpenEXR is an image format for films. A common image file keeps a
// number from 0 to 255 per color, so everything brighter than the brightest
// white becomes that white. OpenEXR keeps floating-point numbers, of 16 or 32
// bits. So a render product holds the light that each pixel received, however
// bright, as linear values in ACEScg (include/umbra/base/bridge/ocio/ocio.h).
//
// Channels and layers. A channel is one number per pixel, under a name. An
// OpenEXR file may have any number of them. The part of the name before the
// last dot is the layer: color.R, color.G and color.B are the channels of the
// layer color. OpenEXR sorts the channels of a file by name, whatever order
// they are written in. So a file does not record the order of its layers.
// OpenImageIO reads the layers back sorted by name, and the channels R, G, B
// and A of a layer in that order.
//
// Windows. An OpenEXR image has two rectangles, counted in pixels from the top
// left:
//
//   ┌──────────────────────────┐
//   │ display window           │   the whole image, from (0, 0)
//   │     ┌───────────┐        │   to the resolution
//   │     │ data      │        │
//   │     │ window    │        │   the pixels that the file holds
//   │     └───────────┘        │
//   └──────────────────────────┘
//
// The data window may be smaller than the display window, as here, or reach
// beyond it. See include/umbra/contract/product/image.h.
//
// Parts. A multipart file holds several images, its parts, each with a header
// and channels of its own. A checkpoint is one multipart file.
//
// Crash-safe writes. Writing a large file takes time, and the program or the
// machine may stop halfway through. If umbra wrote over an existing file, the
// old content would be gone and the new one incomplete. So umbra never writes
// over a file. It writes a second file beside it, and renames that one over the
// first only when it is whole:
//
//                     writing      whole        after the rename
//   beauty.exr        old image    old image    new image
//   beauty.exr.tmp    half of new  new image    (gone)
//
// A rename happens in one step. Whoever opens beauty.exr finds the whole old
// file or the whole new one, and never half of either.
//
// The system keeps written bytes in memory for a while before they reach the
// disk. If the machine loses power in that time, the file may have its new name
// and not its content. An image or a checkpoint may stand for hours of
// rendering. So WriteExr and WriteMultipartExr flush twice. To flush is to wait
// until the disk has what the system holds in memory:
//
// 1. They flush the temporary file, before the rename. So a file never has its
//    new name without its content.
// 2. They flush the directory, after the rename. A directory holds the names of
//    its files, and a file does not hold its own. So the disk has the new name
//    once the function returns. The directory may be new as well, and its name
//    is in the one above. So they flush every directory of the file's path.
//
// A loss of power then leaves one of these:
//
//   it comes                      beauty.exr after the machine starts again
//   before the rename             the old image, whole
//   between the rename and the
//   end of the second flush       the old image or the new one, whole
//   once the function returned    the new image, whole
//
// Some file systems cannot flush a directory, and umbra cannot flush one that
// it may not read. There, a loss of power soon after the function returned may
// still leave the old image.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::oiio {

// Initializes OpenImageIO for the process, as the block above says: its loops
// run on oneTBB or on the calling thread, the pools of OpenImageIO and OpenEXR
// have no thread, and its version is logged at debug. Call it once at
// startup, after diagnostic::SetLogSink. Fails with kUnavailable when
// OpenImageIO rejects a setting.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// The type of a channel in a file.
enum class ChannelFormat : std::uint8_t {
  // A 16-bit float. It keeps about 3 decimal digits (11 bits), and values up to
  // 65504. It is enough for color.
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

// An attribute of a part's header: a string, an integer or a double.
struct ExrAttribute {
  // Its name ("umbra:passes").
  std::string_view name;
  // Its value, of the type the header stores.
  std::variant<std::string_view, std::int32_t, double> value;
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
  // The worldToCamera and worldToNDC attributes, which say where the camera
  // that rendered the image stood. They take a point of the world to the space
  // of the camera, and to its place on the image, in normalized device
  // coordinates (include/umbra/base/math/spaces.h). Each is a 4 × 4 matrix, row
  // after row, for points written as rows; see
  // include/umbra/base/math/transform.h.
  std::array<float, 16> world_to_camera{};
  std::array<float, 16> world_to_ndc{};
  // The width of a pixel over its height, as displayed.
  float pixel_aspect_ratio = 1.0F;
  // Its chromaticities attribute, which says what its R, G and B mean
  // (include/umbra/base/bridge/ocio/ocio.h). It holds the CIE x and y of the
  // three primaries, then of the white. None writes no attribute.
  std::optional<std::array<float, 8>> chromaticities;
  // Its software attribute: the program that wrote it.
  std::string_view software;
  // Its USD time code, written as its frame attribute. None at the default
  // time.
  std::optional<quantity::TimeCode> time_code;
  // Its framesPerSecond attribute: OpenEXR's standard rate of a sequence of
  // frames. None writes no attribute. OpenEXR stores a rational as a signed
  // numerator and an unsigned denominator, which the bridge converts to.
  std::optional<quantity::Rational> frames_per_second;
  // The other attributes of its header.
  std::span<const ExrAttribute> attributes;
};

// How WriteExr compresses a file's pixels, by OpenImageIO's name. ZIP loses
// nothing. It compresses 16 rows of pixels at a time.
inline constexpr std::string_view kExrCompression = "zip";

// What WriteExr wrote.
struct ExrWritten {
  // The file's size on disk, after it replaces the old file.
  quantity::Bytes bytes{0};
  // The number of channels, over every layer.
  std::uint64_t channels = 0;
};

// Writes `image`, its layers in order, compressed as kExrCompression says. It
// creates the file's missing parent directories. It writes a temporary file,
// the file's name with .tmp appended, and flushes it to the disk. Then it
// renames it over the file, and flushes its directories. So the disk has the
// image once this returns, and a loss of power before that leaves the old file
// or the new one whole (see the file's description). Fails with kInternal when
// a layer does not hold a value per channel per pixel. Fails with kUnavailable
// when it cannot write, and then the file stays as it was. The one exception is
// a flush of a directory that fails: the new file is then in place, and may
// not outlast a loss of power. On a file system that cannot flush a directory,
// it succeeds, with the same doubt.
[[nodiscard]] std::expected<ExrWritten, core::Error> WriteExr(
    const ExrImage& image);

// An attribute of a part's header as ReadExrHeader and ReadMultipartExr read
// it, which owns its name and value.
struct ExrReadAttribute {
  // Its name ("umbra:passes").
  std::string name;
  // Its value: a string, an integer, a double, or floats. A float, a vector
  // or a matrix gives its floats in order, a matrix row after row.
  std::variant<std::string, std::int32_t, double, std::vector<float>> value;
};

// A layer of an OpenEXR file, as ReadExrHeader reads it.
struct ExrHeaderLayer {
  // Its name: the part of its channels' names before the last dot. The
  // channels without a dot are in the layer "".
  std::string name;
  // The names of its channels, without the layer ("R"), in the order that
  // OpenImageIO gives them.
  std::vector<std::string> channels;
  // The format that the file stores its channels in: kFloat when any of them
  // is stored in more than 16 bits, and kHalf otherwise.
  ChannelFormat format = ChannelFormat::kHalf;
};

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
  // Its layers, in the order of their first channel. So they are sorted by
  // name, as OpenEXR keeps them.
  std::vector<ExrHeaderLayer> layers;
  // Its USD time code, read from its frame attribute, if it has one.
  std::optional<quantity::TimeCode> time_code;
  // Its framesPerSecond attribute, if it has one that a Rational holds.
  // OpenEXR's denominator is unsigned. So the attribute counts when its
  // denominator is from 1 to 2³¹ − 1.
  std::optional<quantity::Rational> frames_per_second;
  // The attributes of its header that are strings, integers, doubles or made
  // of floats, as ReadMultipartExr reads them.
  std::vector<ExrReadAttribute> attributes;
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

// Reads the channels `channels` of `layer` in the first part of the OpenEXR
// file `file`, as floats. Each pixel of the data window gives one float per
// channel, in the order of `channels`. The pixels run row by row from the top
// left. ReadExrRgb is this function with the channels R, G and B. Fails as
// ReadExrRgb does, and with kInvalidArgument when the layer lacks one of the
// channels.
[[nodiscard]] std::expected<std::vector<float>, core::Error> ReadExrLayer(
    std::string_view file, std::string_view layer,
    std::span<const std::string_view> channels);

// Checks that the file to replace is still the one that was read, before a
// write puts its own in its place. It returns an error to keep the file that is
// there.
using ReplaceCheck = std::function<std::expected<void, core::Error>()>;

// One layer and some attributes to add to an OpenEXR file that exists, as
// AddExrLayer adds them.
struct ExrAddition {
  // The path of the file. It has one part.
  std::string_view file;
  // The layer, over the file's data window. A layer of the same name in the
  // file is replaced.
  ExrLayer layer;
  // The attributes to set. An attribute of the same name in the file takes the
  // new value.
  std::span<const ExrAttribute> attributes;
  // Called once the new file is whole, and before it replaces the old one.
  // Empty checks nothing.
  ReplaceCheck check;
};

// Adds `addition`'s layer and attributes to its file. Every other channel and
// attribute of the file keeps its name, its format and its value: a half stays
// the same half, and a float the same float. The file is replaced as WriteExr
// replaces one, through a temporary file, which `addition.check` is called on
// before the rename. Gives the size of the new file and the number of its
// channels.
//
// Fails with kNotFound when the file does not exist, and with kInvalidArgument
// when it has more than one part. Fails with kInternal when the layer does not
// hold a value per channel per pixel of the data window. Fails with the error
// of the check, and leaves the file as it is, when the check fails. Fails with
// kUnavailable when it cannot read or write, and then the file stays as it was,
// with the one exception that WriteExr has.
[[nodiscard]] std::expected<ExrWritten, core::Error> AddExrLayer(
    const ExrAddition& addition);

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

// Writes `parts`, at least one, in order, as one OpenEXR file at `file`. The
// file is OpenEXR whatever its name, compressed as kExrCompression says. It
// creates the file's missing parent directories. It writes a temporary file,
// the file's name with .tmp appended, and flushes it to the disk. Then it
// renames the temporary file over `file`, and flushes its directories. So the
// disk has the file once this returns, and a loss of power before that leaves
// the old file or the new one whole. Fails with kInternal when no part is
// given, or a layer does not hold a value per channel per pixel. Fails with
// kUnavailable when it cannot write, and then the file stays as it was, with
// the one exception that WriteExr has.
[[nodiscard]] std::expected<ExrWritten, core::Error> WriteMultipartExr(
    std::string_view file, std::span<const ExrPart> parts);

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

// Reads every part of the OpenEXR file `file` as ReadMultipartExr does, but for
// their pixels: `pixels` is empty. It fails as ReadMultipartExr does, and does
// not notice a damaged pixel, since nothing looks at them.
[[nodiscard]] std::expected<std::vector<ExrReadPart>, core::Error>
ReadMultipartHeaders(std::string_view file);

// Reads the first part of the OpenEXR file `file` as ReadMultipartExr does, but
// for its pixels: `pixels` is empty. So it reads a few kilobytes of a file of
// any size. Fails as ReadMultipartExr does. A file whose pixels are damaged
// does not fail, since nothing looks at them.
[[nodiscard]] std::expected<ExrReadPart, core::Error> ReadFirstPartHeader(
    std::string_view file);

// The SHA-1 digest of `bytes`, as 40 hex digits. Two contents that differ by
// accident do not share a digest. A person who sets out to make two contents
// with the same SHA-1 can do so. So a digest finds a wrong copy, and not a
// forged one.
[[nodiscard]] std::string Sha1(std::span<const std::byte> bytes);

// The SHA-1 digest of the file at `path`, as Sha1 gives it. It reads the
// file 1 MiB at a time. Fails with kUnavailable when the file cannot be
// read.
[[nodiscard]] std::expected<std::string, core::Error> Sha1OfFile(
    std::string_view path);

}  // namespace umbra::base::bridge::oiio

UMBRA_ASSUME_NONNULL_END
