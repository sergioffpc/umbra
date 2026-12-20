// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The writer of a movie. A movie is one AV1 stream of HDR10 pictures in an
// MP4 file. FFmpeg drives libaom to encode it
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). The caller
// hands the bridge pictures already in the movie's signal, 10-bit Y′CbCr
// 4:2:0, and the static metadata the caller measured. The bridge encodes and
// muxes them, and decides nothing about how they look. This file owns what
// AV1, the MP4 container, HDR10 and its static metadata are.
//
// AV1. A movie is a sequence of pictures shown at a frame rate. Neighboring
// pictures are much alike, and so are neighboring blocks of one picture. A
// codec stores what they share once. AV1 codes a picture in four steps:
// 1. It splits the picture into blocks.
// 2. It predicts each block from blocks already decoded. Intra prediction
//    uses the same picture. Inter prediction uses pictures before or after
//    it, along motion vectors.
// 3. It transforms the residual, the difference from the prediction, into
//    frequencies.
// 4. It quantizes each coefficient: it divides the coefficient by a step and
//    rounds the result.
//
// Quantization is the only step that loses quality. A larger step stores
// fewer bits and gives a coarser picture. AV1's quantizer index, from 0 to
// 255, picks the step. libaom's cq-level, from 0 to 63, maps onto that index.
// In constant-quality mode the encoder keeps one index for every picture. It
// spends on each picture as many bits as its content needs, and aims at no
// bitrate. libaom's cpu-used sets how hard the encoder searches for good
// predictions. Its value 0 gives the slowest search and the smallest file.
// cpu-used changes the file's size and the encoding time, and barely the
// quality. The coded stream is a sequence of OBUs (open bitstream units). Its
// sequence header OBU carries the picture's size, bit depth, chroma
// subsampling and color description.
//
// The signal. Primaries, white points and transfer functions fix what an RGB
// triple means. include/umbra/base/bridge/ocio/ocio.h explains them. A picture
// is coded as Y′CbCr, not as RGB. Y′CbCr derives from nonlinear R′G′B′, whose
// components have already passed through the transfer function below. Y′ is
// the luma, and Cb and Cr are two color differences:
//
//   Y′ = K_R·R′ + (1 − K_R − K_B)·G′ + K_B·B′
//   Cb = (B′ − Y′) / (2·(1 − K_B))
//   Cr = (R′ − Y′) / (2·(1 − K_R))
//
// BT.2020's non-constant-luminance matrix has K_R = 0.2627 and K_B = 0.0593.
// The eye resolves color far less finely than brightness. So 4:2:0 stores Cb
// and Cr at half the width and half the height of Y′, one pair per 2 × 2 luma
// samples. The picture's width and height must therefore be even. Each sample
// has 10 bits, in limited range:
// - Y′ runs from 64 (black) to 940 (peak);
// - Cb and Cr run from 64 to 960, around 512 (no color difference);
// - the codes outside these ranges are headroom and footroom.
//
// HDR10. A display's signal carries absolute light. SMPTE ST 2084's
// perceptual quantizer (PQ) maps a luminance F_D in [0, 10000] cd/m² to a
// signal E′ in [0, 1]. With Y = F_D / 10000:
//
//   E′ = ((c₁ + c₂·Yᵐ¹) / (1 + c₃·Yᵐ¹))ᵐ²
//
// The constants are m₁ = 2610/16384, m₂ = 2523/4096 × 128, c₁ = 3424/4096,
// c₂ = 2413/4096 × 32 and c₃ = 2392/4096 × 32. PQ's steps follow the eye's
// contrast sensitivity. So 10 bits hold 0.0001 to 10000 cd/m² without
// visible banding.
//
// HDR10 is four things: the PQ transfer, BT.2020's primaries and matrix, 10
// bits per sample, and two pieces of static metadata. The static metadata
// holds for the whole movie. It tells a player how far the content reaches.
// The player then tone-maps the content onto a display that reaches less far.
// - The mastering display (SMPTE ST 2086) is the color volume of the display
//   the content was made for. It holds the display's three primaries and its
//   white point, as CIE 1931 xy chromaticities. It also holds the display's
//   least and greatest luminance, in cd/m². No pixel of the content lies
//   outside that volume.
// - The content light levels (CTA-861.3) are MaxCLL and MaxFALL, both in
//   cd/m². A pixel's light level is the greatest of its linear R, G and B.
//   MaxCLL is the light level of the movie's brightest pixel. MaxFALL is the
//   greatest average light level of any one picture.
//
// The color description uses the codes of ITU-T H.273. AV1's sequence header
// and MP4's colr box both use them: primaries 9 (BT.2020), transfer 16 (PQ),
// matrix 9 (BT.2020 non-constant luminance).
//
// MP4. An MP4 file is a tree of boxes (the ISO base media file format). Each
// box holds a size, a four-letter type and its content. The mdat box holds
// the coded pictures, called samples. The moov box describes them. It holds a
// track with the time scale and the duration of each sample, which give the
// frame rate. The track's sample entry, av01 for AV1, holds five boxes:
// - av1C: the sequence header OBU;
// - colr: the H.273 codes and the range;
// - pasp: the sample aspect ratio, the width of a pixel over its height;
// - mdcv: the mastering display;
// - clli: the content light levels.
//
// Sources:
// - P. de Rivaz, J. Haughton, "AV1 Bitstream & Decoding Process
//   Specification", version 1.0.0 with Errata 1, Alliance for Open Media,
//   2019, https://aomediacodec.github.io/av1-spec/av1-spec.pdf. Used: the
//   OBUs (section 5.3), the color config of the sequence header (sections
//   5.5.2 and 6.4.2), quantization (section 7.12).
// - ISO/IEC 14496-12, "Information technology — Coding of audio-visual
//   objects — Part 12: ISO base media file format", 2022. Used: boxes,
//   tracks, sample entries, and the colr and pasp boxes.
// - ISO/IEC 14496-14, "Information technology — Coding of audio-visual
//   objects — Part 14: MP4 file format", 2020.
// - Alliance for Open Media, "AV1 Codec ISO Media File Format Binding",
//   version 1.2.0, 2019, https://aomediacodec.github.io/av1-isobmff/. Used:
//   the av01 sample entry and the av1C box.
// - SMPTE ST 2084:2014, "High Dynamic Range Electro-Optical Transfer
//   Function of Mastering Reference Displays", DOI 10.5594/SMPTE.ST2084.2014.
//   Used: the PQ curve and its constants (section 5).
// - SMPTE ST 2086:2018, "Mastering Display Color Volume Metadata Supporting
//   High Luminance and Wide Color Gamut Images",
//   DOI 10.5594/SMPTE.ST2086.2018.
// - CTA-861.3-A, "HDR Static Metadata Extensions", Consumer Technology
//   Association, 2016. Used: MaxCLL and MaxFALL.
// - ITU-R BT.2020-2, "Parameter values for ultra-high definition television
//   systems for production and international programme exchange", 2015.
//   Used: the primaries and the non-constant-luminance matrix.
// - ITU-R BT.2100-2, "Image parameter values for high dynamic range
//   television for use in production and international programme
//   exchange", 2018. Used: PQ in Y′CbCr and the 10-bit limited range
//   (table 9).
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

// How the samples of the pictures map to color. The AV1 sequence header and
// the MP4's colr box both flag it, so that players never guess. The defaults
// are HDR10's.
struct ColorDescription {
  // The chromaticities R′, G′ and B′ stand for.
  ColorPrimaries primaries = ColorPrimaries::kBt2020;
  // How R′, G′ and B′ encode light.
  TransferCharacteristics transfer = TransferCharacteristics::kPq;
  // How Y′, Cb and Cr derive from R′, G′ and B′.
  MatrixCoefficients matrix = MatrixCoefficients::kBt2020NonConstantLuminance;
  // Which codes the samples use.
  ColorRange range = ColorRange::kLimited;
};

// A CIE 1931 xy chromaticity: the hue and saturation of a color, without
// its luminance. Each coordinate lies in [0, 1]. It is no point of space, but
// a plain pair, as the mastering display's metadata carries it.
struct Chromaticity {
  // The share of the tristimulus X in X + Y + Z.
  double x = 0.0;
  // The share of the tristimulus Y in X + Y + Z.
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
  // Cb: (width / 2) × (height / 2) samples.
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
