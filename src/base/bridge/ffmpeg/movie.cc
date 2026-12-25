// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the bridge writes a movie through FFmpeg.
// include/umbra/base/bridge/ffmpeg/movie.h explains AV1, the signal, HDR10 and
// MP4.
//
// FFmpeg's encoder takes pictures and gives packets, the coded pictures. It may
// hold several pictures before it gives the first packet. FFmpeg's MP4 muxer
// takes the packets and writes the file.
//
// Movie::Open opens a movie in five steps:
// 1. Check the spec. The size is even and positive, and the ratios are
//    positive. The encoder has at least one thread. Its quality and speed lie
//    in libaom's ranges by their types. The metadata lies in PQ's and xy's
//    ranges.
// 2. Find FFmpeg's libaom AV1 encoder. Create an MP4 output, with one stream,
//    on the movie's file name with .tmp appended. Creating the output also
//    finds the MP4 muxer.
// 3. Configure the encoder, and open it. The configuration is:
//    a. the size, and 10-bit 4:2:0;
//    b. a time base of one tick per picture, 1 / frame rate. A time base is the
//       length of the unit in which times are counted;
//    c. the sample aspect ratio, the color description and the threads;
//    d. no bitrate, and libaom's cq-level (FFmpeg's crf), cpu-used and row-mt.
//       With no bitrate, cq-level selects constant-quality mode;
//    e. the position of the color samples. FFmpeg's encoder takes no notice of
//       the position in its own fields, so it goes to libaom by libaom's name,
//       through FFmpeg's option aom-params. libaom writes it into the sequence
//       header, and the muxer copies it from there into the av1C box;
//    f. the global-header flag, which the MP4 muxer asks for. MP4 keeps the
//       sequence header in the sample entry's av1C box, not in the stream.
// 4. Describe the stream. Copy the encoder's parameters to the stream. The
//    muxer writes them into the av01 sample entry and the colr and pasp boxes.
//    Add the mastering display and the content light levels to the stream as
//    side data. The muxer writes them as the mdcv and clli boxes. The
//    chromaticities become fractions over 50000, and the luminances fractions
//    over 10000. These are the steps of those boxes.
// 5. Open the file and write the MP4's header. Allocate the one picture and the
//    one packet that every Append reuses.
//
// Movie::Append appends a picture in two steps:
// 1. Check the planes' sizes. Make the picture's buffers writable, since the
//    encoder may still hold the last ones. Copy each plane in row by row, since
//    FFmpeg leaves room after each row.
// 2. Stamp the picture with its index, the time at which a player shows it, and
//    send it to the encoder. Write every packet the encoder has ready. Each
//    packet's times move from the encoder's time base to the stream's, which
//    the muxer chose.
//
// Movie::Finish finishes the movie in two steps:
// 1. Send the encoder the end of the stream. Write the packets it still holds,
//    until it says it has no more.
// 2. Write the MP4's trailer, its moov box. Close the temporary file and rename
//    it over the movie's file.

#include "umbra/base/bridge/ffmpeg/movie.h"

// FFmpeg's headers are C, without C++ guards of their own.
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/codec.h>
#include <libavcodec/codec_par.h>
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
#include <libavformat/avio.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>
#include <libavutil/pixfmt.h>
#include <libavutil/rational.h>
}

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/rational.h"

namespace umbra::base::bridge::ffmpeg {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::core::HandleOwner;

// FFmpeg's name of libaom's AV1 encoder.
constexpr const char* kEncoderName = "libaom-av1";

// FFmpeg's name of the MP4 muxer.
constexpr const char* kMuxerName = "mp4";

// The samples' format: three planes, Y′ then Cb then Cr. The chroma planes
// have half the width and half the height. Each sample has 10 bits in a
// 16-bit word of the machine's byte order.
constexpr AVPixelFormat kPixelFormat = AV_PIX_FMT_YUV420P10;

// The steps of the mdcv box of ISO/IEC 14496-12, after SMPTE ST 2086. A
// chromaticity coordinate is stored in steps of 1/50000, or 0.00002.
constexpr int kChromaticityDenominator = 50000;
// A luminance is stored in steps of 1/10000 cd/m², or 0.0001 cd/m².
constexpr int kLuminanceDenominator = 10000;

// The greatest luminance a PQ signal encodes.
constexpr quantity::Nits<double> kPqPeak(10000.0);

// FFmpeg's reason for its error `code`, a negative AVERROR. When FFmpeg
// knows no reason, it names the code.
std::string Reason(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> text{};
  if (av_strerror(code, text.data(), text.size()) < 0) {
    return std::format("FFmpeg error {}", code);
  }
  return {text.data()};
}

// The kUnavailable error "cannot write '<file>': <reason>".
Error CannotWrite(std::string_view file, std::string_view reason) {
  return {ErrorCode::kUnavailable,
          std::format("cannot write '{}': {}", file, reason)};
}

// The kUnavailable error "cannot write '<file>': <what>: <reason>", with
// FFmpeg's reason for `code`.
Error FfmpegError(std::string_view file, std::string_view what, int code) {
  return CannotWrite(file, std::format("{}: {}", what, Reason(code)));
}

// The kInvalidArgument error "cannot write '<file>': <reason>".
Error Invalid(std::string_view file, std::string_view reason) {
  return {ErrorCode::kInvalidArgument,
          std::format("cannot write '{}': {}", file, reason)};
}

// Frees an encoder. avcodec_free_context takes a pointer to the pointer,
// and nulls it.
void FreeCodec(AVCodecContext* codec) { avcodec_free_context(&codec); }

// Frees a picture and its buffers.
void FreeFrame(AVFrame* frame) { av_frame_free(&frame); }

// Frees a packet and its data.
void FreePacket(AVPacket* packet) { av_packet_free(&packet); }

// Closes the file of an output, if the file is open. Then frees the output
// and its streams.
void FreeFormat(AVFormatContext* const format) {
  avio_closep(&format->pb);
  avformat_free_context(format);
}

// `ratio` as FFmpeg's rational, still exact. Both hold two signed 32-bit
// integers.
AVRational RationalOf(quantity::Rational ratio) {
  return av_make_q(ratio.Numerator(), ratio.Denominator());
}

// `value` as a fraction over `denominator`. StepsOf rounds the numerator to
// the nearest integer, so the value lands on the nearest step of
// 1 / `denominator`.
AVRational StepsOf(double value, int denominator) {
  return av_make_q(
      static_cast<int>(std::lround(value * static_cast<double>(denominator))),
      denominator);
}

// FFmpeg's code of `primaries`, which is H.273's. Each of umbra's color
// enumerations has one value. A value outside it maps to unspecified.
AVColorPrimaries PrimariesOf(ColorPrimaries primaries) {
  return primaries == ColorPrimaries::kBt2020 ? AVCOL_PRI_BT2020
                                              : AVCOL_PRI_UNSPECIFIED;
}
// FFmpeg's code of `transfer`, which is H.273's.
AVColorTransferCharacteristic TransferOf(TransferCharacteristics transfer) {
  return transfer == TransferCharacteristics::kPq ? AVCOL_TRC_SMPTE2084
                                                  : AVCOL_TRC_UNSPECIFIED;
}
// FFmpeg's code of `matrix`, which is H.273's.
AVColorSpace MatrixOf(MatrixCoefficients matrix) {
  return matrix == MatrixCoefficients::kBt2020NonConstantLuminance
             ? AVCOL_SPC_BT2020_NCL
             : AVCOL_SPC_UNSPECIFIED;
}
// FFmpeg's code of `range`. AVCOL_RANGE_MPEG is the limited range.
AVColorRange RangeOf(ColorRange range) {
  return range == ColorRange::kLimited ? AVCOL_RANGE_MPEG
                                       : AVCOL_RANGE_UNSPECIFIED;
}

// libaom's option for `position`, as FFmpeg's aom-params takes it: a name and a
// value. A position outside the enumeration maps to unknown.
const char* PositionOptionOf(ChromaSamplePosition position) {
  return position == ChromaSamplePosition::kTopLeft
             ? "chroma-sample-position=colocated"
             : "chroma-sample-position=unknown";
}

// Whether the bit `flag` is set in `flags`, a field of FFmpeg's flags.
bool HasFlag(int flags, int flag) {
  return (static_cast<unsigned>(flags) & static_cast<unsigned>(flag)) != 0U;
}

// `flags` with the bit `flag` set.
int WithFlag(int flags, int flag) {
  return static_cast<int>(static_cast<unsigned>(flags) |
                          static_cast<unsigned>(flag));
}

// Sets libaom's options of `spec` on the encoder `context`, which is not yet
// open. The options are cq-level, cpu-used, row-mt and the position of the
// color samples. On failure it returns FFmpeg's negative code.
int SetEncoderOptions(const AVCodecContext& context, const MovieSpec& spec) {
  const Encoding& encoding = spec.encoding;
  int result =
      av_opt_set_int(context.priv_data, "crf", encoding.quality.Level(), 0);
  if (result >= 0) {
    result = av_opt_set_int(context.priv_data, "cpu-used",
                            encoding.speed.Level(), 0);
  }
  if (result >= 0) {
    result = av_opt_set_int(context.priv_data, "row-mt", 1, 0);
  }
  if (result >= 0) {
    result = av_opt_set(context.priv_data, "aom-params",
                        PositionOptionOf(spec.color.chroma_position), 0);
  }
  return result;
}

// Whether `ratio` is positive. Its denominator always is, so its numerator
// decides.
bool IsPositive(quantity::Rational ratio) { return ratio.Numerator() > 0; }

// Whether `chromaticity` is a valid one: both xy coordinates lie in
// [0, 1].
bool IsChromaticity(const Chromaticity& chromaticity) {
  return chromaticity.x >= 0.0 && chromaticity.x <= 1.0 &&
         chromaticity.y >= 0.0 && chromaticity.y <= 1.0;
}

// Checks the size, ratios and thread count of `spec`. It fails with
// kInvalidArgument, and names the first group of values out of range.
std::expected<void, Error> CheckPictures(const MovieSpec& spec) {
  const auto [width, height] = spec.size;
  if (width <= 0 || height <= 0 || width % 2 != 0 || height % 2 != 0) {
    return std::unexpected(Invalid(
        spec.file, std::format("{}×{} is not an even, positive size of 4:2:0 "
                               "pictures",
                               width, height)));
  }
  if (!IsPositive(spec.frame_rate) || !IsPositive(spec.sample_aspect_ratio)) {
    return std::unexpected(
        Invalid(spec.file,
                "the frame rate and the sample aspect ratio must "
                "be positive"));
  }
  if (spec.encoding.threads < 1) {
    return std::unexpected(Invalid(
        spec.file,
        std::format("{} threads are not at least 1", spec.encoding.threads)));
  }
  return {};
}

// Checks the static metadata of `spec`. It fails with kInvalidArgument.
std::expected<void, Error> CheckMetadata(const MovieSpec& spec) {
  const MasteringDisplay& display = spec.mastering_display;
  const bool are_chromaticities =
      std::ranges::all_of(display.primaries, IsChromaticity) &&
      IsChromaticity(display.white_point);
  if (!are_chromaticities || display.min_luminance < quantity::Nits<double>() ||
      display.min_luminance >= display.max_luminance ||
      display.max_luminance > kPqPeak) {
    return std::unexpected(Invalid(
        spec.file, std::format("the mastering display, from {} to {} cd/m², "
                               "is not a display PQ can describe",
                               display.min_luminance.Value(),
                               display.max_luminance.Value())));
  }
  const ContentLightLevel& light = spec.content_light_level;
  if (light.max_frame_average_light_level > light.max_content_light_level) {
    return std::unexpected(Invalid(
        spec.file, std::format("MaxFALL {} is above MaxCLL {}",
                               light.max_frame_average_light_level.Value(),
                               light.max_content_light_level.Value())));
  }
  return {};
}

// Adds `display` to `parameters` as side data, which the muxer writes as
// the mdcv box. On failure it returns FFmpeg's negative code.
int AddMasteringDisplay(AVCodecParameters& parameters,
                        const MasteringDisplay& display) {
  std::size_t size = 0;
  AVMasteringDisplayMetadata* const metadata =
      av_mastering_display_metadata_alloc_size(&size);
  if (metadata == nullptr) {
    return AVERROR(ENOMEM);
  }
  const auto [red, green, blue] = display.primaries;
  metadata->display_primaries[0][0] = StepsOf(red.x, kChromaticityDenominator);
  metadata->display_primaries[0][1] = StepsOf(red.y, kChromaticityDenominator);
  metadata->display_primaries[1][0] =
      StepsOf(green.x, kChromaticityDenominator);
  metadata->display_primaries[1][1] =
      StepsOf(green.y, kChromaticityDenominator);
  metadata->display_primaries[2][0] = StepsOf(blue.x, kChromaticityDenominator);
  metadata->display_primaries[2][1] = StepsOf(blue.y, kChromaticityDenominator);
  metadata->white_point[0] =
      StepsOf(display.white_point.x, kChromaticityDenominator);
  metadata->white_point[1] =
      StepsOf(display.white_point.y, kChromaticityDenominator);
  // FFmpeg takes a luminance in cd/m², as a fraction.
  metadata->min_luminance =
      StepsOf(display.min_luminance.Value(), kLuminanceDenominator);
  metadata->max_luminance =
      StepsOf(display.max_luminance.Value(), kLuminanceDenominator);
  metadata->has_primaries = 1;
  metadata->has_luminance = 1;
  // On success the side data owns the metadata.
  if (av_packet_side_data_add(&parameters.coded_side_data,
                              &parameters.nb_coded_side_data,
                              AV_PKT_DATA_MASTERING_DISPLAY_METADATA, metadata,
                              size, 0) == nullptr) {
    av_free(metadata);
    return AVERROR(ENOMEM);
  }
  return 0;
}

// Adds `light` to `parameters` as side data, which the muxer writes as the
// clli box. On failure it returns FFmpeg's negative code.
int AddContentLightLevel(AVCodecParameters& parameters,
                         const ContentLightLevel& light) {
  std::size_t size = 0;
  AVContentLightMetadata* const metadata =
      av_content_light_metadata_alloc(&size);
  if (metadata == nullptr) {
    return AVERROR(ENOMEM);
  }
  // FFmpeg takes both levels in whole cd/m².
  metadata->MaxCLL = light.max_content_light_level.Value();
  metadata->MaxFALL = light.max_frame_average_light_level.Value();
  if (av_packet_side_data_add(
          &parameters.coded_side_data, &parameters.nb_coded_side_data,
          AV_PKT_DATA_CONTENT_LIGHT_LEVEL, metadata, size, 0) == nullptr) {
    av_free(metadata);
    return AVERROR(ENOMEM);
  }
  return 0;
}

// Copies `samples` into the plane at `data`. The samples are `height` rows
// of `width` samples, without padding. The plane's rows lie `linesize` bytes
// apart.
void CopyPlane(std::span<const std::uint16_t> samples, std::int32_t width,
               std::int32_t height, std::uint8_t* data, int linesize) {
  const std::size_t row_bytes =
      static_cast<std::size_t>(width) * sizeof(std::uint16_t);
  const auto stride = static_cast<std::size_t>(linesize);
  const auto rows = static_cast<std::size_t>(height);
  // SAFETY: av_frame_get_buffer allocated the plane with `rows` rows of
  // `linesize` bytes each, and linesize is at least the bytes of a row.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<std::uint8_t> plane(data, stride * rows);
  UMBRA_UNSAFE_BUFFER_END
  const std::span<const std::byte> source = std::as_bytes(samples);
  for (std::size_t row = 0; row < rows; ++row) {
    std::ranges::copy(
        source.subspan(row * row_bytes, row_bytes),
        std::as_writable_bytes(plane.subspan(row * stride, row_bytes)).begin());
  }
}

}  // namespace

// The encoder and the output of a movie, and the movie's state.
struct Movie::Encoder {
  // The movie's state. It is open until Finish, or until an error leaves
  // the encoder or the file in a state no call can continue from.
  enum class State : std::uint8_t { kOpen, kFailed, kFinished };

  Encoder() = default;
  Encoder(const Encoder&) = delete;
  Encoder& operator=(const Encoder&) = delete;
  Encoder(Encoder&&) = delete;
  Encoder& operator=(Encoder&&) = delete;
  // Closes the temporary file. It removes the file unless the movie is
  // finished.
  ~Encoder() {
    format.reset();
    if (state != State::kFinished && !temporary.empty()) {
      std::error_code error;
      std::filesystem::remove(temporary, error);
    }
  }

  // Creates the MP4 output on the temporary file, with its one stream.
  [[nodiscard]] std::expected<void, Error> CreateOutput();
  // Creates and opens the encoder for `spec`.
  [[nodiscard]] std::expected<void, Error> OpenCodec(const AVCodec& av1,
                                                     const MovieSpec& spec);
  // Describes the stream from the encoder and the metadata of `spec`.
  [[nodiscard]] std::expected<void, Error> DescribeStream(
      const MovieSpec& spec) const;
  // Opens the file, writes the MP4's header, and allocates the picture and
  // the packet that Append reuses.
  [[nodiscard]] std::expected<void, Error> WriteHeader();
  // Sends the encoder `picture`, or the end of the stream when `picture` is
  // null. Then it writes every packet the encoder has ready.
  [[nodiscard]] std::expected<void, Error> Encode(const AVFrame* picture) const;
  // Writes every packet the encoder has ready, until the encoder needs a
  // picture or has ended.
  [[nodiscard]] std::expected<void, Error> WritePackets() const;
  // Writes the trailer, closes the temporary file and renames it over the
  // movie's file.
  [[nodiscard]] std::expected<MovieWritten, Error> Close();

  // The movie's file, which the error messages name.
  std::string file;
  // The temporary file the movie is written into: the movie's file name
  // with .tmp appended.
  std::filesystem::path temporary;
  // The pictures' width and height, in pixels.
  std::array<std::int32_t, 2> size{};
  // The MP4 output, with its file once open.
  HandleOwner<AVFormatContext*, &FreeFormat> format;
  // The output's one stream, which the output owns.
  AVStream* stream = nullptr;
  // libaom's encoder, through FFmpeg.
  HandleOwner<AVCodecContext*, &FreeCodec> codec;
  // The picture Append copies into, reused.
  HandleOwner<AVFrame*, &FreeFrame> frame;
  // The packet the encoder's output is received into, reused.
  HandleOwner<AVPacket*, &FreePacket> packet;
  // The pictures appended.
  std::uint64_t pictures = 0;
  // See State.
  State state = State::kOpen;
};

std::expected<void, Error> Movie::Encoder::CreateOutput() {
  AVFormatContext* created = nullptr;
  const int result = avformat_alloc_output_context2(
      &created, nullptr, kMuxerName, temporary.c_str());
  format.reset(created);
  if (result < 0 || created == nullptr) {
    return std::unexpected(
        FfmpegError(file, "FFmpeg has no MP4 muxer", result));
  }
  stream = avformat_new_stream(created, nullptr);
  if (stream == nullptr) {
    return std::unexpected(
        FfmpegError(file, "cannot add a stream", AVERROR(ENOMEM)));
  }
  return {};
}

std::expected<void, Error> Movie::Encoder::OpenCodec(const AVCodec& av1,
                                                     const MovieSpec& spec) {
  codec.reset(avcodec_alloc_context3(&av1));
  AVCodecContext* const context = codec.get();
  if (context == nullptr) {
    return std::unexpected(
        FfmpegError(file, "cannot create the encoder", AVERROR(ENOMEM)));
  }
  context->width = size.at(0);
  context->height = size.at(1);
  context->pix_fmt = kPixelFormat;
  context->time_base = av_inv_q(RationalOf(spec.frame_rate));
  context->framerate = RationalOf(spec.frame_rate);
  context->sample_aspect_ratio = RationalOf(spec.sample_aspect_ratio);
  context->color_primaries = PrimariesOf(spec.color.primaries);
  context->color_trc = TransferOf(spec.color.transfer);
  context->colorspace = MatrixOf(spec.color.matrix);
  context->color_range = RangeOf(spec.color.range);
  context->thread_count = spec.encoding.threads;
  context->bit_rate = 0;
  if (HasFlag(format.get()->oformat->flags, AVFMT_GLOBALHEADER)) {
    context->flags = WithFlag(context->flags, AV_CODEC_FLAG_GLOBAL_HEADER);
  }
  int result = SetEncoderOptions(*context, spec);
  if (result >= 0) {
    result = avcodec_open2(context, &av1, nullptr);
  }
  if (result < 0) {
    return std::unexpected(
        FfmpegError(file, "cannot open libaom's AV1 encoder", result));
  }
  return {};
}

std::expected<void, Error> Movie::Encoder::DescribeStream(
    const MovieSpec& spec) const {
  AVCodecParameters& parameters = *stream->codecpar;
  int result = avcodec_parameters_from_context(&parameters, codec.get());
  if (result >= 0) {
    result = AddMasteringDisplay(parameters, spec.mastering_display);
  }
  if (result >= 0) {
    result = AddContentLightLevel(parameters, spec.content_light_level);
  }
  if (result < 0) {
    return std::unexpected(
        FfmpegError(file, "cannot describe the stream", result));
  }
  stream->time_base = codec.get()->time_base;
  stream->avg_frame_rate = RationalOf(spec.frame_rate);
  stream->sample_aspect_ratio = RationalOf(spec.sample_aspect_ratio);
  return {};
}

std::expected<void, Error> Movie::Encoder::WriteHeader() {
  AVFormatContext* const output = format.get();
  int result = avio_open(&output->pb, temporary.c_str(), AVIO_FLAG_WRITE);
  if (result < 0) {
    return std::unexpected(FfmpegError(file, "cannot open it", result));
  }
  result = avformat_write_header(output, nullptr);
  if (result < 0) {
    return std::unexpected(
        FfmpegError(file, "cannot write the header", result));
  }
  frame.reset(av_frame_alloc());
  packet.reset(av_packet_alloc());
  if (frame.get() == nullptr || packet.get() == nullptr) {
    return std::unexpected(
        FfmpegError(file, "cannot allocate a picture", AVERROR(ENOMEM)));
  }
  AVFrame& picture = *frame.get();
  picture.format = kPixelFormat;
  picture.width = size.at(0);
  picture.height = size.at(1);
  result = av_frame_get_buffer(&picture, 0);
  if (result < 0) {
    return std::unexpected(
        FfmpegError(file, "cannot allocate a picture", result));
  }
  return {};
}

std::expected<void, Error> Movie::Encoder::Encode(
    const AVFrame* picture) const {
  const int result = avcodec_send_frame(codec.get(), picture);
  if (result < 0) {
    return std::unexpected(FfmpegError(file, "cannot encode", result));
  }
  return WritePackets();
}

std::expected<void, Error> Movie::Encoder::WritePackets() const {
  AVPacket* const received = packet.get();
  while (true) {
    int result = avcodec_receive_packet(codec.get(), received);
    if (result == AVERROR(EAGAIN) || result == AVERROR_EOF) {
      return {};
    }
    if (result < 0) {
      return std::unexpected(FfmpegError(file, "cannot encode", result));
    }
    av_packet_rescale_ts(received, codec.get()->time_base, stream->time_base);
    received->stream_index = stream->index;
    // av_interleaved_write_frame takes the packet's data, and leaves the
    // packet empty.
    result = av_interleaved_write_frame(format.get(), received);
    if (result < 0) {
      return std::unexpected(FfmpegError(file, "cannot write", result));
    }
  }
}

std::expected<MovieWritten, Error> Movie::Encoder::Close() {
  AVFormatContext* const output = format.get();
  int result = av_write_trailer(output);
  if (result < 0) {
    return std::unexpected(
        FfmpegError(file, "cannot write the trailer", result));
  }
  result = avio_closep(&output->pb);
  if (result < 0) {
    return std::unexpected(FfmpegError(file, "cannot close it", result));
  }
  std::error_code error;
  const std::uintmax_t bytes = std::filesystem::file_size(temporary, error);
  if (!error) {
    std::filesystem::rename(temporary, file, error);
  }
  if (error) {
    return std::unexpected(CannotWrite(file, error.message()));
  }
  return MovieWritten{.bytes = quantity::Bytes(bytes), .pictures = pictures};
}

Movie::Movie(std::unique_ptr<Encoder> encoder) : encoder_(std::move(encoder)) {}
Movie::Movie(Movie&& other) noexcept = default;
Movie& Movie::operator=(Movie&& other) noexcept = default;
Movie::~Movie() = default;

std::expected<Movie, Error> Movie::Open(const MovieSpec& spec) {
  auto checked =
      CheckPictures(spec).and_then([&] { return CheckMetadata(spec); });
  if (!checked.has_value()) {
    return std::unexpected(std::move(checked.error()));
  }
  const AVCodec* av1 = avcodec_find_encoder_by_name(kEncoderName);
  if (av1 == nullptr) {
    return std::unexpected(
        CannotWrite(spec.file, "FFmpeg has no libaom AV1 encoder"));
  }
  auto encoder = std::make_unique<Encoder>();
  encoder->file = std::string(spec.file);
  encoder->temporary = std::filesystem::path(encoder->file + ".tmp");
  encoder->size = spec.size;
  Encoder& opened = *encoder;
  auto written = opened.CreateOutput()
                     .and_then([&] { return opened.OpenCodec(*av1, spec); })
                     .and_then([&] { return opened.DescribeStream(spec); })
                     .and_then([&] { return opened.WriteHeader(); });
  if (!written.has_value()) {
    return std::unexpected(std::move(written.error()));
  }
  return Movie(std::move(encoder));
}

std::expected<void, Error> Movie::Append(const Picture& picture) {
  if (encoder_ == nullptr || encoder_->state != Encoder::State::kOpen) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "cannot append to a movie no longer open"));
  }
  Encoder& encoder = *encoder_;
  const auto [width, height] = encoder.size;
  const auto luma =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  if (picture.y.size() != luma || picture.cb.size() != luma / 4 ||
      picture.cr.size() != luma / 4) {
    return std::unexpected(Invalid(
        encoder.file,
        std::format("planes of {}, {} and {} samples are not a {}×{} picture",
                    picture.y.size(), picture.cb.size(), picture.cr.size(),
                    width, height)));
  }
  AVFrame& frame = *encoder.frame.get();
  if (const int result = av_frame_make_writable(&frame); result < 0) {
    encoder.state = Encoder::State::kFailed;
    return std::unexpected(
        FfmpegError(encoder.file, "cannot allocate a picture", result));
  }
  CopyPlane(picture.y, width, height, frame.data[0], frame.linesize[0]);
  CopyPlane(picture.cb, width / 2, height / 2, frame.data[1],
            frame.linesize[1]);
  CopyPlane(picture.cr, width / 2, height / 2, frame.data[2],
            frame.linesize[2]);
  frame.pts = static_cast<std::int64_t>(encoder.pictures);
  auto encoded = encoder.Encode(&frame);
  if (!encoded.has_value()) {
    encoder.state = Encoder::State::kFailed;
    return encoded;
  }
  ++encoder.pictures;
  return {};
}

std::expected<MovieWritten, Error> Movie::Finish() {
  if (encoder_ == nullptr || encoder_->state != Encoder::State::kOpen) {
    return std::unexpected(
        Error(ErrorCode::kInternal, "cannot finish a movie no longer open"));
  }
  Encoder& encoder = *encoder_;
  auto written =
      encoder.Encode(nullptr).and_then([&] { return encoder.Close(); });
  encoder.state =
      written.has_value() ? Encoder::State::kFinished : Encoder::State::kFailed;
  return written;
}

}  // namespace umbra::base::bridge::ffmpeg
