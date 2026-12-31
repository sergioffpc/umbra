// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The writer of a movie, one MP4 file with one AV1 stream of HDR10 pictures.
// This file owns how a movie is coded, the perceptual quantizer (PQ), HDR10 and
// its metadata, and the MP4 file.
//
// What the bridge does. The caller hands the bridge pictures that are already
// in the movie's signal, the numbers that a player expects, and some facts that
// it measured about them. The bridge compresses the pictures with FFmpeg and
// libaom, and packs them into the file
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). It decides
// nothing about how they look. umbra::movie does, in
// include/umbra/movie/encode.h and include/umbra/movie/hdr10.h.
//
// Why a movie is coded. A picture of 1920 × 1080 pixels, in the numbers
// explained below, takes about 3.9 MB. At 24 pictures per second, that is 93 MB
// for each second of the movie. But two pictures in a row are nearly the same,
// and so are two neighboring parts of one picture. A codec is a way to store
// only what is new. umbra's is AV1.
//
// How AV1 codes a picture. It takes four steps:
// 1. It splits the picture into blocks.
// 2. It predicts each block from what the player has decoded by then. The
//    prediction may continue the blocks beside it in the same picture (intra
//    prediction). Or it may be a piece of another picture, earlier or later,
//    moved by a distance that the file records, the motion vector (inter
//    prediction).
// 3. It subtracts the prediction from the block. What is left, the residual, is
//    close to 0 wherever the prediction was good. It then turns the residual
//    into frequencies: a few numbers for what changes slowly across the block,
//    and the rest for its fine detail. Most of those are close to 0 too.
// 4. It quantizes each number: it divides the number by a step and rounds the
//    result. With a step of 10, 47 becomes 5 and 3 becomes 0. The player
//    multiplies by the step, and gets 50 and 0. Small numbers and zeros take
//    very little room.
//
//   block ──▶ − prediction ──▶ frequencies ──▶ ÷ step, rounded ──▶ file
//
// Constant quality. Rounding is the only step that loses anything. A larger
// step gives a smaller file and a coarser picture. AV1 numbers its steps with a
// quantizer index, from 0 to 255. libaom's own setting, cq-level, goes from 0
// to 63 and maps onto that index. In constant-quality mode, which umbra uses,
// the encoder keeps one index for every picture. A picture with much detail
// then takes more bits than a plain one, and both look as good. The encoder
// aims at no size.
//
// Speed. The better the predictions, the smaller the file. libaom's cpu-used
// says how hard the encoder searches for good ones. Its value 0 gives the
// slowest search and the smallest file. It changes the size of the file and the
// time to encode, and barely the quality.
//
// Brightness and color apart. Primaries, white points and transfer functions
// say which color three numbers mean (include/umbra/base/bridge/ocio/ocio.h). A
// movie does not store a pixel's red, green and blue. It stores one brightness,
// Y′, and two color differences, Cb and Cr: how much bluer, and how much
// redder, the pixel is than its brightness alone. The mark in Y′ says that it
// is computed from encoded values, and not from light itself.
//
// The split pays because the eye sees fine detail in brightness better than in
// color. So the movie keeps a Y′ for every pixel, and one Cb and one Cr for
// each block of 2 × 2 pixels. This is chroma subsampling, and its name here is
// 4:2:0 (include/umbra/movie/hdr10.h). The width and the height of a picture
// must therefore be even.
//
// Each number has 10 bits, so it is a code from 0 to 1023. A movie uses the
// limited range, which leaves some codes free at both ends (the footroom and
// the headroom):
// - Y′ runs from 64 (black) to 940 (the brightest);
// - Cb and Cr run from 64 to 960, and 512 is no color.
//
// The perceptual quantizer. A screen for movies shows light from a small
// fraction of a cd/m² to a thousand or more. A cd/m² is the unit of how bright
// a surface looks (luminance). A movie has only about a thousand codes to cover
// all of it. If each code were 10 cd/m² above the last, a dark scene, all of it
// below 10, would have one or two codes. The eye would see bands. At 1000
// cd/m², the same step of 10 is one part in a hundred, and barely visible. The
// eye notices a change by its share of the light that is there.
//
// The perceptual quantizer (PQ) is the curve that spaces the codes as the eye
// does. It maps a luminance from 0 to 10000 cd/m² to a signal from 0 to 1:
//
//   luminance, cd/m²    0.1     1      10     100    1000   10000
//   signal              0.06    0.15   0.30   0.51   0.75   1
//
// So half of the codes cover the light below 100 cd/m². With 10 bits, PQ covers
// 0.0001 to 10000 cd/m² without visible bands. PQ also carries absolute light.
// In most signals, 1 means the brightest that the screen can do. In PQ, 0.75
// means 1000 cd/m² on every screen.
//
// HDR10. HDR10 is the common format of movies with a high dynamic range, which
// means that they hold very dark and very bright light together. It is four
// things: PQ, the primaries and the matrix of BT.2020, 10 bits per number, and
// two pieces of metadata for the whole movie.
//
// Why the metadata. A movie may hold light of 1000 cd/m², and a screen may
// reach only 600. The player then has to squeeze the light into what the screen
// can show. To choose how, it has to know how far the movie reaches:
// - The mastering display (SMPTE ST 2086) is the display that the movie was
//   made for: the chromaticities of its three primaries and its white, and its
//   least and greatest luminance, in cd/m². No pixel of the movie asks for more
//   than that display could show.
// - The content light levels (CTA-861.3) are measured on the movie itself, in
//   cd/m². The light level of a pixel is the greatest of its linear R, G and B.
//   MaxCLL is the light level of the brightest pixel of the movie. MaxFALL is
//   the average light level of a picture, for the picture where it is greatest.
//
// The file also says how its numbers map to color, so that no player has to
// guess. It does so with the codes of ITU-T H.273: primaries 9 (BT.2020),
// transfer 16 (PQ), matrix 9 (BT.2020 non-constant luminance). And it says
// which pixel of a block of 2 × 2 its Cb and its Cr stand for, with a code of
// AV1's own: 2, the top left pixel.
//
// MP4. The coded pictures need a file that says when to show each one. An MP4
// file is a tree of boxes. Each box holds its size, a type of four letters, and
// its content. These are the ones that matter here:
//
//   movie.mp4
//     ├── mdat           the coded pictures, called samples
//     └── moov           what they are
//           └── track    how long each sample shows, so the frame rate
//                 └── av01      the format of the samples, AV1
//                       ├── av1C    the sequence header, described below, and
//                       │           a copy of the place of the color samples
//                       ├── colr    the H.273 codes and the range
//                       ├── pasp    a pixel's width over its height
//                       ├── mdcv    the mastering display
//                       └── clli    the content light levels
//
// AV1's stream is a sequence of units named OBUs (open bitstream units). One of
// them, the sequence header, says what holds for the whole movie: the size of a
// picture, the bits per number, the chroma subsampling with the place of its
// samples, and the color codes. The MP4 keeps it in av1C, so that a player can
// set itself up before it reads a picture.
//
// The formulas. umbra::movie computes the signal with these. R′, G′ and B′ are
// the encoded red, green and blue. For BT.2020, K_R = 0.2627 and K_B = 0.0593:
//
//   Y′ = K_R·R′ + (1 − K_R − K_B)·G′ + K_B·B′
//   Cb = (B′ − Y′) / (2·(1 − K_B))
//   Cr = (R′ − Y′) / (2·(1 − K_R))
//
// PQ maps a luminance F, in cd/m², to the signal E′, with Y = F / 10000:
//
//   E′ = ((c₁ + c₂·Yᵐ¹) / (1 + c₃·Yᵐ¹))ᵐ²
//
// Its constants are m₁ = 2610/16384, m₂ = 2523/4096 × 128, c₁ = 3424/4096, c₂ =
// 2413/4096 × 32 and c₃ = 2392/4096 × 32. umbra::movie computes the way back,
// from the signal to the luminance.
//
// Sources:
// - P. de Rivaz, J. Haughton, "AV1 Bitstream & Decoding Process Specification",
//   version 1.0.0 with Errata 1, Alliance for Open Media, 2019,
//   https://aomediacodec.github.io/av1-spec/av1-spec.pdf. Used: the OBUs
//   (section 5.3), the color config of the sequence header (sections 5.5.2 and
//   6.4.2), quantization (section 7.12).
// - ISO/IEC 14496-12, "Information technology — Coding of audio-visual objects
//   — Part 12: ISO base media file format", 2022. Used: boxes, tracks, sample
//   entries, and the colr and pasp boxes.
// - ISO/IEC 14496-14, "Information technology — Coding of audio-visual objects
//   — Part 14: MP4 file format", 2020.
// - Alliance for Open Media, "AV1 Codec ISO Media File Format Binding", version
//   1.2.0, 2019, https://aomediacodec.github.io/av1-isobmff/. Used: the av01
//   sample entry and the av1C box.
// - SMPTE ST 2084:2014, "High Dynamic Range Electro-Optical Transfer Function
//   of Mastering Reference Displays", DOI 10.5594/SMPTE.ST2084.2014. Used: the
//   PQ curve and its constants (section 5).
// - SMPTE ST 2086:2018, "Mastering Display Color Volume Metadata Supporting
//   High Luminance and Wide Color Gamut Images", DOI 10.5594/SMPTE.ST2086.2018.
// - CTA-861.3-A, "HDR Static Metadata Extensions", Consumer Technology
//   Association, 2016. Used: MaxCLL and MaxFALL.
// - ITU-R BT.2020-2, "Parameter values for ultra-high definition television
//   systems for production and international programme exchange", 2015. Used:
//   the primaries, the non-constant-luminance matrix, and the place of the
//   color samples (table 5).
// - ITU-R BT.2100-2, "Image parameter values for high dynamic range television
//   for use in production and international programme exchange", 2018. Used: PQ
//   in Y′CbCr and the 10-bit limited range (table 9).
// - ITU-T H.273, "Coding-independent code points for video signal type
//   identification", 2021. Used: the codes of the color description.

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::ffmpeg {

// The color primaries of the pictures, as an H.273 code. The primaries are
// the chromaticities of the pictures' R, G, B and white.
enum class ColorPrimaries : std::uint8_t {
  // BT.2020: red (0.708, 0.292), green (0.170, 0.797), blue (0.131, 0.046),
  // white D65 (0.3127, 0.3290).
  kBt2020 = 9,
};

// The transfer function of the pictures, as an H.273 code. It maps a signal
// value to light.
enum class TransferCharacteristics : std::uint8_t {
  // SMPTE ST 2084's PQ, in absolute cd/m². See the file's description.
  kPq = 16,
};

// The matrix from R′G′B′ to Y′CbCr, as an H.273 code.
enum class MatrixCoefficients : std::uint8_t {
  // BT.2020's non-constant-luminance matrix, with K_R = 0.2627 and
  // K_B = 0.0593. See the file's description.
  kBt2020NonConstantLuminance = 9,
};

// The range of codes the samples use.
enum class ColorRange : std::uint8_t {
  // Limited (studio) range in 10 bits: Y′ from 64 to 940, Cb and Cr from 64
  // to 960. It is H.273's VideoFullRangeFlag 0.
  kLimited,
};

// The place in its block of 2 × 2 pixels that a Cb and a Cr stand for, as
// AV1's code (chroma_sample_position, section 6.4.2 of the specification). The
// samples have to be filtered around that place
// (include/umbra/movie/hdr10.h).
enum class ChromaSamplePosition : std::uint8_t {
  // The top left pixel of the block, where BT.2020 puts it. AV1 names it
  // CSP_COLOCATED.
  kTopLeft = 2,
};

// How the samples of the pictures map to color. The AV1 sequence header flags
// all of it, so that players never guess. The MP4 repeats the position of the
// color samples in its av1C box, and the rest in its colr box. The defaults are
// HDR10's.
struct ColorDescription {
  // The chromaticities R′, G′ and B′ stand for.
  ColorPrimaries primaries = ColorPrimaries::kBt2020;
  // How R′, G′ and B′ encode light.
  TransferCharacteristics transfer = TransferCharacteristics::kPq;
  // How Y′, Cb and Cr derive from R′, G′ and B′.
  MatrixCoefficients matrix = MatrixCoefficients::kBt2020NonConstantLuminance;
  // Which codes the samples use.
  ColorRange range = ColorRange::kLimited;
  // Which pixel of its block a Cb and a Cr stand for.
  ChromaSamplePosition chroma_position = ChromaSamplePosition::kTopLeft;
};

// A CIE 1931 xy chromaticity: which color a light is, without how bright it is
// (include/umbra/base/colorimetry/colorimetry.h). Each coordinate lies in
// [0, 1]. It is no point of space, but a plain pair, as the mastering display's
// metadata carries it.
struct Chromaticity {
  // The share of X in X + Y + Z, the three numbers of CIE XYZ.
  double x = 0.0;
  // The share of Y in X + Y + Z.
  double y = 0.0;
};

// The mastering display of SMPTE ST 2086: the display the pictures were
// made for. The MP4 stores the chromaticities in steps of 0.00002, and the
// luminances in steps of 0.0001 cd/m². The bridge rounds each value to its
// nearest step.
struct MasteringDisplay {
  // The CIE 1931 xy chromaticities of its red, green and blue primaries, in
  // that order, each coordinate in [0, 1].
  std::array<Chromaticity, 3> primaries{};
  // The xy chromaticity of its white, in [0, 1].
  Chromaticity white_point;
  // Its least luminance. It is at least 0 and below max_luminance.
  quantity::Nits<double> min_luminance;
  // Its greatest luminance. It is at most 10000 cd/m², PQ's peak.
  quantity::Nits<double> max_luminance;
};

// The content light levels of CTA-861.3. The caller measures them over the
// whole movie before the bridge writes it. A pixel's light level is the
// greatest of its linear R, G and B.
struct ContentLightLevel {
  // MaxCLL: the light level of the movie's brightest pixel, in whole cd/m².
  quantity::Nits<std::uint16_t> max_content_light_level;
  // MaxFALL: the greatest average light level of any one picture, in whole
  // cd/m². It is at most MaxCLL.
  quantity::Nits<std::uint16_t> max_frame_average_light_level;
};

// libaom's cq-level: how coarsely the encoder quantizes, in constant-quality
// mode. It goes from 0, the finest quantizer and the largest file, to 63.
// The quality and the speed are two small integers that sit side by side.
// As two types, one never passes for the other
// (docs/adr/0069-quantities-carry-their-unit.md, rule 9). A default quality
// is 0.
class Quality {
 public:
  // libaom's greatest cq-level, as FFmpeg accepts it. The least is 0.
  static constexpr std::int32_t kMaxLevel = 63;

  constexpr Quality() = default;

  // The cq-level `level`, within [0, kMaxLevel]. Any other level aborts, in
  // every build
  // (docs/adr/0059-invariants-no-type-expresses-are-asserted.md).
  constexpr explicit Quality(std::int32_t level) : level_(level) {
    UMBRA_ASSERT(level >= 0 && level <= kMaxLevel,
                 "libaom's cq-level lies within [0, 63]");
  }

  // The raw cq-level, which the bridge hands FFmpeg as its crf.
  [[nodiscard]] constexpr std::int32_t Level() const { return level_; }

  // Two qualities are equal when their levels are.
  [[nodiscard]] friend constexpr bool operator==(Quality, Quality) = default;

 private:
  // The cq-level, within [0, kMaxLevel].
  std::int32_t level_ = 0;
};

// libaom's cpu-used: how much of its search the encoder skips. It goes from
// 0, the slowest search and the smallest file, to 8. A default speed is 0.
class Speed {
 public:
  // libaom's greatest cpu-used, as FFmpeg accepts it. The least is 0.
  static constexpr std::int32_t kMaxLevel = 8;

  constexpr Speed() = default;

  // The cpu-used `level`, within [0, kMaxLevel]. Any other level aborts, in
  // every build.
  constexpr explicit Speed(std::int32_t level) : level_(level) {
    UMBRA_ASSERT(level >= 0 && level <= kMaxLevel,
                 "libaom's cpu-used lies within [0, 8]");
  }

  // The raw cpu-used, which the bridge hands FFmpeg.
  [[nodiscard]] constexpr std::int32_t Level() const { return level_; }

  // Two speeds are equal when their levels are.
  [[nodiscard]] friend constexpr bool operator==(Speed, Speed) = default;

 private:
  // The cpu-used, within [0, kMaxLevel].
  std::int32_t level_ = 0;
};

// How libaom encodes, in constant-quality mode. See the file's description.
struct Encoding {
  // libaom's cq-level.
  Quality quality;
  // libaom's cpu-used.
  Speed speed;
  // The threads libaom encodes on, at least 1. FFmpeg caps them at 64.
  // libaom also encodes rows of blocks in parallel (row-mt).
  std::int32_t threads = 1;
};

// What Movie::Open writes.
struct MovieSpec {
  // The path of the MP4 file. The bridge writes MP4 whether or not the name
  // ends in ".mp4". The file's directory must exist.
  std::string_view file;
  // The width and height of every picture, in pixels. Both are positive, and
  // even, as 4:2:0 needs.
  std::array<std::int32_t, 2> size{};
  // The width of a pixel over its height, as displayed. Square pixels have
  // 1/1. It is above 0. The bridge converts it to FFmpeg's own rational.
  quantity::Rational sample_aspect_ratio{1, 1};
  // The pictures shown per second, as an exact ratio: 24000/1001 is not
  // 23.976. It is above 0.
  quantity::Rational frame_rate;
  // How the samples map to color.
  ColorDescription color;
  // The display the pictures were made for.
  MasteringDisplay mastering_display;
  // The movie's measured light levels.
  ContentLightLevel content_light_level;
  // How libaom encodes.
  Encoding encoding;
};

// One picture, as three planes of 10-bit samples in limited range. Each
// sample sits in the low 10 bits of a 16-bit word. Rows run from the top, and
// each row from the left, with no padding between rows. The spans view the
// caller's memory. Append reads it, and keeps no view after it returns.
struct Picture {
  // Y′: width × height samples.
  std::span<const std::uint16_t> y;
  // Cb: (width / 2) × (height / 2) samples. Each lies where the movie's
  // ChromaSamplePosition says.
  std::span<const std::uint16_t> cb;
  // Cr: (width / 2) × (height / 2) samples.
  std::span<const std::uint16_t> cr;
};

// What Movie::Finish wrote.
struct MovieWritten {
  // The file's size on disk.
  quantity::Bytes bytes{0};
  // The pictures it holds.
  std::uint64_t pictures = 0;
};

// A movie being written. The bridge writes it into a temporary file, the
// movie's file name with .tmp appended. Finish renames the temporary file
// over the movie's file, so no half-written movie file exists. A Movie
// destroyed unfinished removes its temporary file. A Movie is not
// thread-safe. libaom encodes on threads of its own.
class UMBRA_OWNER Movie {
 public:
  // Opens the movie `spec` describes, and writes its header. It fails with:
  // - kInvalidArgument on a size, a ratio, a thread count or static metadata
  //   outside its range;
  // - kUnavailable, with FFmpeg's reason, when FFmpeg has no libaom AV1
  //   encoder or MP4 muxer, or cannot open or write the file.
  [[nodiscard]] static std::expected<Movie, core::Error> Open(
      const MovieSpec& spec);

  Movie(const Movie&) = delete;
  Movie& operator=(const Movie&) = delete;
  // Takes `other`'s movie, and leaves `other` with none.
  Movie(Movie&& other) noexcept;
  // Abandons this movie, as the destructor does, and takes `other`'s.
  Movie& operator=(Movie&& other) noexcept;
  // Closes and removes the temporary file of a movie not finished.
  ~Movie();

  // Encodes `picture` as the next picture of the movie. A player shows it
  // 1 / frame rate seconds after the last. libaom holds some pictures back to
  // look ahead, so the file grows in bursts. It fails with:
  // - kInvalidArgument when a plane's size does not match the movie's;
  // - kInternal when the movie is no longer open: finished, failed or moved
  //   from;
  // - kUnavailable when FFmpeg cannot encode or write the picture. The movie
  //   is then failed, and can only be destroyed.
  [[nodiscard]] std::expected<void, core::Error> Append(const Picture& picture);

  // Encodes the pictures libaom still holds, and writes the MP4's index, its
  // moov box. Then it closes the temporary file and renames it over the
  // movie's file. It fails with:
  // - kInternal when the movie is no longer open: finished, failed or moved
  //   from;
  // - kUnavailable when FFmpeg or the rename fails. The movie's file is then
  //   left as it was.
  [[nodiscard]] std::expected<MovieWritten, core::Error> Finish();

 private:
  // FFmpeg's state of the movie. Only the bridge's sources see its types.
  struct Encoder;

  // Owns `encoder`, which is open and has written its header.
  explicit Movie(std::unique_ptr<Encoder> encoder);

  // The movie's encoder. It is null once the Movie is moved from.
  std::unique_ptr<Encoder> encoder_;
};

}  // namespace umbra::base::bridge::ffmpeg

UMBRA_ASSUME_NONNULL_END
