// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The writer of a movie: one AV1 stream of HDR10 pictures in an MP4 file,
// encoded by libaom through FFmpeg
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). The caller
// hands it pictures already in the movie's signal, 10-bit Y′CbCr 4:2:0, and
// the metadata it measured; the bridge encodes and muxes them, and decides
// nothing about how they look. This file owns what AV1, the MP4 container
// and HDR10 with its static metadata are.
//
// AV1. A movie is pictures shown one after another at a frame rate.
// Neighboring pictures, and neighboring blocks of one picture, are much
// alike, and a codec stores what they share once. AV1 splits each
// picture into blocks, predicts each block from blocks already decoded, in
// the same picture (intra prediction) or in pictures before or after it
// (inter prediction, along motion vectors), and stores only the residual,
// the difference from the prediction, transformed into frequencies and
// quantized: each coefficient is divided by a step and rounded. The step is
// where quality is lost, and the only place: a larger step stores fewer
// bits and a coarser picture. AV1's quantizer index, from 0 to 255, picks the
// step; libaom's cq-level, from 0 to 63, maps onto it. In constant-quality
// mode the encoder keeps that index for every picture, and spends on each
// as many bits as its content needs, rather than aiming at a bitrate. How
// hard the encoder searches for good predictions (cpu-used, from 0, the
// slowest and smallest, up) changes the size of the file and the time it
// takes, barely its quality. The coded stream is a sequence of OBUs (open
// bitstream units); its sequence header OBU carries the picture's size, bit
// depth, chroma subsampling and color description.
//
// The signal. Primaries, white points and transfer functions, which fix
// what an RGB triple means, are explained in include/umbra/ext/ocio/ocio.h.
// A picture is not coded as RGB but as Y′CbCr, from nonlinear
// R′G′B′ (each component already through the transfer function below):
// luma Y′ = K_R·R′ + (1 − K_R − K_B)·G′ + K_B·B′, and the two color
// differences Cb = (B′ − Y′) / (2·(1 − K_B)) and Cr = (R′ − Y′) /
// (2·(1 − K_R)). BT.2020's non-constant-luminance matrix has K_R = 0.2627 and
// K_B = 0.0593. The eye resolves color far less finely than brightness, so
// in 4:2:0 Cb and Cr are stored at half the width and half the height of Y′,
// one pair per 2 × 2 luma samples; the picture's width and height must be
// even. Each sample has 10 bits, in limited range: Y′ from 64 (black) to 940
// (peak), Cb and Cr from 64 to 960 around 512 (no color difference); the
// codes outside are headroom and footroom.
//
// HDR10. A display's signal carries absolute light. SMPTE ST 2084's
// perceptual quantizer (PQ) maps a luminance F_D, from 0 to 10000 cd/m²,
// to a signal E′ from 0 to 1, with Y = F_D / 10000:
//
//   E′ = ((c₁ + c₂·Yᵐ¹) / (1 + c₃·Yᵐ¹))ᵐ²
//
// where m₁ = 2610/16384, m₂ = 2523/4096 × 128, c₁ = 3424/4096,
// c₂ = 2413/4096 × 32 and c₃ = 2392/4096 × 32. Its steps follow the eye's
// contrast sensitivity, so 10 bits hold 0.0001 to 10000 cd/m² without
// visible banding. HDR10 is that transfer, BT.2020's primaries and matrix,
// 10 bits per sample, and two pieces of static metadata, one for the whole
// movie, which tell a player how far the content reaches, so that it can
// tone-map it onto a display that reaches less far:
//
// - The mastering display (SMPTE ST 2086): the color volume of the display
//   the content was made for, its three primaries and its white point as
//   CIE 1931 xy chromaticities, and its least and greatest luminance, in
//   cd/m². No pixel of the content lies outside it.
// - The content light levels (CTA-861.3): MaxCLL, the light level of the
//   brightest pixel of the whole movie, and MaxFALL, the greatest over its
//   pictures of a picture's average light level, both in cd/m², where a
//   pixel's light level is the greatest of its linear R, G and B.
//
// The codes of the color description are those of ITU-T H.273, which AV1's
// sequence header and MP4's colr box both use: primaries 9 (BT.2020),
// transfer 16 (PQ), matrix 9 (BT.2020 non-constant luminance).
//
// MP4. An MP4 file is a tree of boxes, each a size, a four-letter type and
// its content (the ISO base media file format). The coded pictures, the
// samples, lie in an mdat box; the moov box describes them: a track with
// the time scale and the duration of each sample, from which the frame rate
// follows, and its sample entry, av01 for AV1, which holds the av1C box
// (the sequence header OBU), the colr box (the H.273 codes and the range),
// the pasp box (the sample aspect ratio, the width of a pixel over its
// height), and the mdcv and clli boxes (the mastering display and the
// content light levels).
//
// Sources:
// - P. de Rivaz, J. Haughton, "AV1 Bitstream & Decoding Process
//   Specification", version 1.0.0 with Errata 1, Alliance for Open Media,
//   2019, https://aomediacodec.github.io/av1-spec/av1-spec.pdf; the OBUs
//   (section 5.3), the color config of the sequence header (sections 5.5.2
//   and 6.4.2), quantization (section 7.12).
// - ISO/IEC 14496-12, "Information technology — Coding of audio-visual
//   objects — Part 12: ISO base media file format", 2022; boxes, tracks,
//   sample entries, and the colr and pasp boxes.
// - ISO/IEC 14496-14, "Information technology — Coding of audio-visual
//   objects — Part 14: MP4 file format", 2020.
// - Alliance for Open Media, "AV1 Codec ISO Media File Format Binding",
//   version 1.2.0, 2019, https://aomediacodec.github.io/av1-isobmff/; the av01
//   sample entry and the av1C box.
// - SMPTE ST 2084:2014, "High Dynamic Range Electro-Optical Transfer
//   Function of Mastering Reference Displays", DOI 10.5594/SMPTE.ST2084.2014;
//   the PQ curve and its constants (section 5).
// - SMPTE ST 2086:2018, "Mastering Display Color Volume Metadata Supporting
//   High Luminance and Wide Color Gamut Images",
//   DOI 10.5594/SMPTE.ST2086.2018.
// - CTA-861.3-A, "HDR Static Metadata Extensions", Consumer Technology
//   Association, 2016; MaxCLL and MaxFALL.
// - ITU-R BT.2020-2, "Parameter values for ultra-high definition television
//   systems for production and international programme exchange", 2015;
//   the primaries and the non-constant-luminance matrix.
// - ITU-R BT.2100-2, "Image parameter values for high dynamic range
//   television for use in production and international programme
//   exchange", 2018; PQ in Y′CbCr and the 10-bit limited range (table 9).
// - ITU-T H.273, "Coding-independent code points for video signal type
//   identification", 2021; the codes of the color description.

#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::ffmpeg {

// The color primaries of the pictures, as an H.273 code: the chromaticities
// of their R, G and B and of their white.
enum class ColorPrimaries : std::uint8_t {
  // BT.2020: red (0.708, 0.292), green (0.170, 0.797), blue (0.131, 0.046),
  // white D65 (0.3127, 0.3290).
  kBt2020 = 9,
};

// The transfer function of the pictures, as an H.273 code: how a signal
// value maps to light.
enum class TransferCharacteristics : std::uint8_t {
  // SMPTE ST 2084's PQ, in absolute cd/m²; see the file's description.
  kPq = 16,
};

// The matrix from R′G′B′ to Y′CbCr, as an H.273 code.
enum class MatrixCoefficients : std::uint8_t {
  // BT.2020's non-constant-luminance matrix, K_R = 0.2627 and
  // K_B = 0.0593; see the file's description.
  kBt2020NonConstantLuminance = 9,
};

// The range of the samples' codes.
enum class ColorRange : std::uint8_t {
  // Limited (studio) range: Y′ from 64 to 940, Cb and Cr from 64 to 960,
  // in 10 bits. H.273's VideoFullRangeFlag 0.
  kLimited,
};

// How the samples of the pictures map to color, flagged in the AV1
// sequence header and in the MP4's colr box so that players never guess.
// Its defaults are HDR10's.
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
// its luminance, each coordinate in [0, 1]. Not a point of space: a
// plain pair, as the mastering display's metadata carries it.
struct Chromaticity {
  // The share of the tristimulus X in X + Y + Z.
  double x = 0.0;
  // The share of the tristimulus Y in X + Y + Z.
  double y = 0.0;
};

// The mastering display of SMPTE ST 2086: the display the pictures were
// made for. The MP4 stores the chromaticities in steps of 0.00002 and the
// luminances in steps of 0.0001 cd/m², to which they are rounded.
struct MasteringDisplay {
  // The CIE 1931 xy chromaticities of its red, green and blue primaries, in
  // that order, each coordinate in [0, 1].
  std::array<Chromaticity, 3> primaries{};
  // The xy chromaticity of its white, in [0, 1].
  Chromaticity white_point;
  // Its least luminance, in cd/m², at least 0 and below max_luminance.
  double min_luminance = 0.0;
  // Its greatest luminance, in cd/m², at most 10000 (PQ's peak).
  double max_luminance = 0.0;
};

// The content light levels of CTA-861.3, measured over the whole movie by
// the caller before it is written (a pixel's light level is the greatest of
// its linear R, G and B).
struct ContentLightLevel {
  // MaxCLL: the light level of the movie's brightest pixel, in cd/m².
  std::uint16_t max_content_light_level = 0;
  // MaxFALL: the greatest over the pictures of a picture's average light
  // level, in cd/m²; at most MaxCLL.
  std::uint16_t max_frame_average_light_level = 0;
};

// A ratio of two integers, kept exact: a frame rate of 24000/1001 is not
// 23.976.
struct Rational {
  // Positive.
  std::int32_t numerator = 0;
  // Positive.
  std::int32_t denominator = 1;
};

// How libaom encodes, in constant-quality mode; see the file's description.
struct Encoding {
  // libaom's cq-level, from 0 (the finest quantizer, the largest file) to
  // 63.
  std::int32_t quality = 0;
  // libaom's cpu-used, from 0 (the slowest search, the smallest file) to 8.
  std::int32_t speed = 0;
  // The threads libaom encodes on, at least 1; FFmpeg caps them at 64.
  // Rows of blocks are encoded in parallel too (row-mt).
  std::int32_t threads = 1;
};

// What Movie::Open writes.
struct MovieSpec {
  // The path of the MP4 file, ".mp4" or not: the bridge writes MP4 whatever
  // its name. Its directory must exist.
  std::string_view file;
  // The width and height of every picture, in pixels; both positive and
  // even, as 4:2:0 needs.
  std::array<std::int32_t, 2> size{};
  // The width of a pixel over its height, as displayed: 1/1 for square
  // pixels.
  Rational sample_aspect_ratio{.numerator = 1, .denominator = 1};
  // The pictures shown per second.
  Rational frame_rate;
  // How the samples map to color.
  ColorDescription color;
  // The display the pictures were made for.
  MasteringDisplay mastering_display;
  // The movie's measured light levels.
  ContentLightLevel content_light_level;
  // How libaom encodes.
  Encoding encoding;
};

// One picture, as three planes of 10-bit samples in limited range, each
// sample in the low 10 bits of a 16-bit word, rows from the top, each row
// from the left, with no padding between rows. Views of the caller's
// memory, read during Append only.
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
  // The file's size on disk, in bytes.
  std::uint64_t bytes = 0;
  // The pictures it holds.
  std::uint64_t pictures = 0;
};

// A movie being written. It is written into its file's name with .tmp
// appended, which Finish renames over the file: the file is never left half
// written, and a movie destroyed unfinished removes the temporary file.
// Not thread-safe; libaom encodes on threads of its own.
class UMBRA_OWNER Movie {
 public:
  // Opens the movie `spec` describes, and writes its header. Fails with
  // kInvalidArgument on a size, a ratio, an encoding or static metadata outside
  // their ranges, and with kUnavailable when FFmpeg has no libaom AV1 encoder
  // or MP4 muxer, or cannot open or write the file, with FFmpeg's reason.
  [[nodiscard]] static std::expected<Movie, core::Error> Open(
      const MovieSpec& spec);

  Movie(const Movie&) = delete;
  Movie& operator=(const Movie&) = delete;
  // Takes `other`'s movie, and leaves it with none.
  Movie(Movie&& other) noexcept;
  // Abandons its own movie, as the destructor does, and takes `other`'s.
  Movie& operator=(Movie&& other) noexcept;
  // Closes and removes the temporary file of a movie not finished.
  ~Movie();

  // Encodes `picture` as the next picture of the movie, shown 1 / frame
  // rate seconds after the last. libaom keeps some pictures before it
  // codes them, to look ahead, so the file grows in bursts. Fails with
  // kInvalidArgument when a plane's size does not match the movie's, with
  // kInternal after Finish, and with kUnavailable when FFmpeg cannot
  // encode or write it, after which the movie can only be destroyed.
  [[nodiscard]] std::expected<void, core::Error> Append(const Picture& picture);

  // Encodes the pictures libaom still keeps, writes the MP4's index (its
  // moov box), closes the file and renames it over the movie's file. Fails
  // with kInternal when called twice, and with kUnavailable when FFmpeg or
  // the rename fails, the file left as it was.
  [[nodiscard]] std::expected<MovieWritten, core::Error> Finish();

 private:
  // FFmpeg's state of the movie, whose types only the bridge's sources see.
  struct Encoder;

  // Owns `encoder`, opened and with its header written.
  explicit Movie(std::unique_ptr<Encoder> encoder);

  // The movie's encoder; null once moved from.
  std::unique_ptr<Encoder> encoder_;
};

}  // namespace umbra::ext::ffmpeg

UMBRA_ASSUME_NONNULL_END
