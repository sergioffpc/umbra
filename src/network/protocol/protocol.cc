// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How each message of the protocol becomes the bytes of a payload, and is read
// back (include/umbra/network/protocol/protocol.h).
//
// 1. Writing. The fields of a struct go one after another, in the order the
//    struct declares them. src/network/protocol/wire.h says how a number, a
//    string, an array, an optional and a duration become bytes. Here is what
//    this file adds:
//    a. A product frame is two numbers of 32 bits, its frame and its product.
//    b. The number of a pass takes 32 bits, and a count of passes 64.
//    c. Pass ranges are an array of ranges, each its first pass and its end.
//       They go sorted and apart, as a PassRanges holds them.
//    d. The figures of a frame go as src/network/protocol/figures_wire.cc
//       writes them. In a kBye they come last, as an optional.
// 2. Reading. Each reader takes the fields in the same order. It checks what
//    the type does not, such as an enum past its last value. A field that does
//    not read fails the reader, which then gives zeros. Whole looks at the end:
//    it refuses the message if the reader failed, or if bytes are left over.
// 3. Sending a film. FilmSender sends one message per call, so that its caller
//    may send others in between:
//    a. The first call sends the header, with the ranges and the number of
//       floats.
//    b. Each later call sends a chunk of at most kFilmChunkBytes, as views of
//       the film's planes. The planes go in order, the count plane first.
//    c. A chunk may hold the end of one plane and the start of the next. It
//       ends where a pixel ends. So the receiver sees one row of floats, in the
//       order in which the film lays them out.

#include "umbra/network/protocol/protocol.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "figures_wire.h"
#include "umbra/base/core/error.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/tcp_transport.h"
#include "wire.h"

namespace umbra::network::protocol {
namespace {

static_assert(kFilmChunkBytes == transport::kUnsentLimit.Value(),
              "a heartbeat waits for about one chunk only if a connection "
              "holds one chunk not yet sent");

using internal::GetFigures;
using internal::PutFigures;
using internal::WireReader;
using internal::WireWriter;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::network::transport::MessageKind;

// The fewest bytes on the wire of each item that a list counts. GetCount
// checks a list's count against them. A pass range is two 32-bit numbers.
constexpr std::uint64_t kRangeBytes = 8;
// A device: its name's length, its kind and its memory, at least.
constexpr std::uint64_t kDeviceBytes = 8 + 1 + 8;
// A string: its length, at least.
constexpr std::uint64_t kStringBytes = 8;
// A time code: its flag, at least.
constexpr std::uint64_t kTimeCodeBytes = 1;
// A layer's digest: its identifier's length and its SHA-1's, at least.
constexpr std::uint64_t kLayerBytes = 2 * kStringBytes;
// A device's commit: its fit and its bytes held.
constexpr std::uint64_t kCommitBytes = 1 + 8;
// A product's view: two 4 × 4 matrices of doubles and a float.
constexpr std::uint64_t kViewBytes = (2 * 16 * 8) + 4;
// A count of passes.
constexpr std::uint64_t kCountBytes = 8;
// The fewest bytes of a device's live figures: 7 absent optionals.
constexpr std::uint64_t kLiveFiguresBytes = 7;

// Sends `payload` as a message of `kind` on `connection`.
std::expected<void, Error> SendWritten(transport::Connection& connection,
                                       MessageKind kind, WireWriter& payload) {
  return connection.SendParts(kind, payload.parts());
}

// An optional time code: a byte, then the time code's double when the byte
// is 1.
void PutTimeCode(WireWriter& out,
                 const std::optional<base::quantity::TimeCode>& time_code) {
  out.Put<std::uint8_t>(time_code.has_value() ? 1 : 0);
  if (time_code.has_value()) {
    out.Put(time_code->Value());
  }
}

// Reads an optional time code, as PutTimeCode writes one. A byte above 1
// fails the read.
std::optional<base::quantity::TimeCode> GetTimeCode(WireReader& wire) {
  const auto has = wire.Get<std::uint8_t>();
  if (has > 1) {
    wire.Fail();
    return std::nullopt;
  }
  return has == 1 ? std::optional(base::quantity::TimeCode(wire.Get<double>()))
                  : std::nullopt;
}

// A product frame: its frame's number, then its product's index.
void PutProduct(WireWriter& out, ProductFrame product) {
  out.Put(product.frame);
  out.Put(product.product);
}

// The product frame PutProduct wrote.
ProductFrame GetProduct(WireReader& wire) {
  ProductFrame product;
  product.frame = wire.Get<base::quantity::FrameIndex>();
  product.product = wire.Get<base::quantity::ProductIndex>();
  return product;
}

// Writes `ranges`: their count, then each range's first pass and end.
void PutRanges(WireWriter& out, const contract::film::PassRanges& ranges) {
  out.Put<std::uint64_t>(ranges.ranges().size());
  for (const contract::film::PassBatch& range : ranges.ranges()) {
    out.Put(range.first);
    out.Put(range.end);
  }
}

// Reads ranges as PutRanges wrote them: sorted, and apart, as a PassRanges
// holds them. A range that is empty, or that starts at or before the end of
// the range before it, fails the message. So each range goes in after the
// last one, and adding it moves no other.
contract::film::PassRanges GetRanges(WireReader& wire) {
  contract::film::PassRanges ranges;
  const std::uint64_t count = wire.GetCount(kRangeBytes);
  ranges.Reserve(contract::film::RangeCount(count));
  for (std::uint64_t index = 0; index < count && !wire.HasFailed(); ++index) {
    const contract::film::PassBatch range{
        .first = wire.Get<base::quantity::PassIndex>(),
        .end = wire.Get<base::quantity::PassIndex>(),
    };
    if (range.end <= range.first ||
        (!ranges.ranges().empty() &&
         range.first <= ranges.ranges().back().end)) {
      wire.Fail();
      break;
    }
    ranges.Add(range);
  }
  return ranges;
}

// A 4 × 4 matrix: its sixteen doubles, row after row.
void PutMatrix(WireWriter& out, const std::array<double, 16>& rows) {
  for (const double value : rows) {
    out.Put(value);
  }
}

// The sixteen doubles PutMatrix wrote.
std::array<double, 16> GetMatrix(WireReader& wire) {
  std::array<double, 16> rows{};
  for (double& value : rows) {
    value = wire.Get<double>();
  }
  return rows;
}

// A transform: the sixteen doubles of its matrix, as PutMatrix writes them.
template <typename From, typename To>
void PutTransform(WireWriter& out,
                  const base::math::Transformd<From, To>& transform) {
  PutMatrix(out, transform.Rows());
}

// A transform from `From` to `To`, read as PutTransform writes it.
template <typename From, typename To>
base::math::Transformd<From, To> GetTransform(WireReader& wire) {
  return base::math::Transformd<From, To>::FromRows(GetMatrix(wire));
}

// `value`, read from `wire`. When `wire` failed or left bytes over, fails
// with kInvalidArgument instead, and names the message's `kind`.
template <typename T>
std::expected<T, Error> Whole(const WireReader& wire, T value,
                              MessageKind kind) {
  if (wire.HasFailed() || !wire.rest().empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("a malformed {} message",
                          transport::MessageKindName(kind))));
  }
  return value;
}

// A device's live figures: 7 optionals, of the time waited in
// nanoseconds, the memory in use and in all, the slowdown's byte, and the
// shares busy, throttled and taken by others, as doubles.
void PutLiveFigures(WireWriter& out,
                    const base::machine::LiveFigures& figures) {
  PutOptionalDuration(out, figures.waited);
  PutOptionalBytes(out, figures.memory_used);
  PutOptionalBytes(out, figures.memory_total);
  PutOptional(out,
              figures.slowdown.transform([](base::machine::Slowdown slowdown) {
                return std::to_underlying(slowdown);
              }));
  for (const std::optional<base::quantity::Fraction>& share :
       {figures.busy, figures.throttled, figures.others}) {
    PutOptional(out, share.transform([](base::quantity::Fraction held) {
      return double{held.Value()};
    }));
  }
}

// A share of a device's time that PutLiveFigures wrote. A share outside 0
// to 1, NaN included, fails the read.
std::optional<base::quantity::Fraction> GetShare(WireReader& wire) {
  const std::optional<double> share = GetOptional<double>(wire);
  if (!share.has_value()) {
    return std::nullopt;
  }
  if (std::isnan(*share) || *share < 0.0 || *share > 1.0) {
    wire.Fail();
    return std::nullopt;
  }
  return base::quantity::Fraction(static_cast<float>(*share));
}

// The live figures PutLiveFigures wrote. A slowdown past kPower fails the
// read.
base::machine::LiveFigures GetLiveFigures(WireReader& wire) {
  base::machine::LiveFigures figures;
  figures.waited = GetOptionalDuration(wire);
  figures.memory_used = GetOptionalBytes(wire);
  figures.memory_total = GetOptionalBytes(wire);
  const std::optional<std::uint8_t> slowdown = GetOptional<std::uint8_t>(wire);
  if (slowdown.has_value() &&
      *slowdown > std::to_underlying(base::machine::Slowdown::kPower)) {
    wire.Fail();
  } else if (slowdown.has_value()) {
    figures.slowdown = static_cast<base::machine::Slowdown>(*slowdown);
  }
  figures.busy = GetShare(wire);
  figures.throttled = GetShare(wire);
  figures.others = GetShare(wire);
  return figures;
}

}  // namespace

base::machine::NamedFigures NamedFiguresOf(
    const NodeDevice& device, const base::machine::LiveFigures& figures) {
  return {
      .device = device.name,
      .memory = device.kind == contract::metric::DeviceKind::kGpu
                    ? base::machine::DeviceMemory::kVram
                    : base::machine::DeviceMemory::kRam,
      .figures = figures,
  };
}

std::vector<base::machine::NamedFigures> NamedFiguresOf(
    std::span<const NodeDevice> devices,
    std::span<const base::machine::LiveFigures> figures) {
  std::vector<base::machine::NamedFigures> named;
  const std::size_t count = std::min(figures.size(), devices.size());
  named.reserve(count);
  for (std::size_t index = 0; index < count; ++index) {
    named.push_back(NamedFiguresOf(devices.subspan(index).front(),
                                   figures.subspan(index).front()));
  }
  return named;
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const RunMessage& run) {
  WireWriter out;
  out.PutString(run.scene);
  out.PutString(run.settings);
  out.Put(run.kind);
  out.Put<std::uint64_t>(run.time_codes.size());
  for (const std::optional<base::quantity::TimeCode>& time_code :
       run.time_codes) {
    PutTimeCode(out, time_code);
  }
  out.Put(run.current_frame);
  return SendWritten(connection, MessageKind::kRun, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const NodeReady& ready) {
  WireWriter out;
  out.Put<std::uint64_t>(ready.devices.size());
  for (const NodeDevice& device : ready.devices) {
    out.PutString(device.name);
    out.Put(device.kind);
    PutBytes(out, device.memory_bytes);
  }
  out.Put<std::uint64_t>(ready.identity.layers.size());
  for (const contract::provenance::LayerDigest& layer : ready.identity.layers) {
    out.PutString(layer.identifier);
    out.PutString(layer.sha1);
  }
  out.PutString(ready.identity.color_config.source);
  out.PutString(ready.identity.color_config.sha1);
  PutDuration(out, ready.load_time);
  return SendWritten(connection, MessageKind::kReady, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const Refusal& refusal) {
  WireWriter out;
  out.PutString(refusal.reason);
  return SendWritten(connection, MessageKind::kRefused, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const FrameAnnouncement& frame) {
  WireWriter out;
  out.Put(frame.frame);
  PutTimeCode(out, frame.time_code);
  out.Put<std::uint64_t>(frame.products.size());
  for (const std::string& product : frame.products) {
    out.PutString(product);
  }
  out.Put<std::uint8_t>(frame.next.has_value() ? 1 : 0);
  out.Put(frame.next.value_or(base::quantity::FrameIndex()));
  return SendWritten(connection, MessageKind::kFrame, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const CommittedFrame& committed) {
  WireWriter out;
  out.Put(committed.frame);
  out.Put<std::uint64_t>(committed.devices.size());
  for (const DeviceCommit& device : committed.devices) {
    out.Put(device.fit);
    PutBytes(out, device.held_bytes);
  }
  out.Put<std::uint64_t>(committed.views.size());
  for (const ProductView& view : committed.views) {
    PutTransform(out, view.world_to_camera);
    PutMatrix(out, view.world_to_ndc.Rows());
    out.Put(view.file_pixel_aspect_ratio);
  }
  return SendWritten(connection, MessageKind::kCommitted, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const PassRequest& request) {
  WireWriter out;
  out.Put(request.frame);
  return SendWritten(connection, MessageKind::kBlockRequest, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const PassBlock& block) {
  WireWriter out;
  PutProduct(out, block.product);
  out.Put(block.passes.first);
  out.Put(block.passes.end);
  PutDuration(out, block.film_interval);
  return SendWritten(connection, MessageKind::kBlock, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const FilmReady& ready) {
  WireWriter out;
  PutProduct(out, ready.product);
  return SendWritten(connection, MessageKind::kFilmReady, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const FilmGrant& grant) {
  WireWriter out;
  PutProduct(out, grant.product);
  return SendWritten(connection, MessageKind::kFilmSend, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const PassesLost& lost) {
  WireWriter out;
  PutProduct(out, lost.product);
  PutRanges(out, lost.ranges);
  out.PutPasses(lost.finished);
  return SendWritten(connection, MessageKind::kPassesLost, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const NodeBye& bye) {
  WireWriter out;
  out.Put(bye.cause);
  out.PutString(bye.reason);
  out.PutString(bye.message);
  out.Put<std::uint8_t>(bye.figures.has_value() ? 1 : 0);
  if (bye.figures.has_value()) {
    PutFigures(out, *bye.figures);
  }
  return SendWritten(connection, MessageKind::kBye, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const RenderNodeFigures& figures) {
  WireWriter out;
  PutFigures(out, figures);
  return SendWritten(connection, MessageKind::kFigures, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const NodeHeartbeat& heartbeat) {
  WireWriter out;
  out.Put(heartbeat.frame);
  out.Put<std::uint64_t>(heartbeat.finished.size());
  for (const base::quantity::PassCount finished : heartbeat.finished) {
    out.PutPasses(finished);
  }
  out.Put<std::uint64_t>(heartbeat.devices.size());
  for (const base::machine::LiveFigures& device : heartbeat.devices) {
    PutLiveFigures(out, device);
  }
  PutOptionalDuration(out, heartbeat.sampled_disk);
  PutOptionalDuration(out, heartbeat.sampled_network);
  return SendWritten(connection, MessageKind::kHeartbeat, out);
}

FilmSender::FilmSender(ProductFrame product, contract::film::PassRanges ranges,
                       std::span<const float> counts,
                       std::span<const contract::product::FilmVar> vars)
    : product_(product), ranges_(std::move(ranges)) {
  rest_.push_back({.rest = std::as_bytes(counts), .pixel = sizeof(float)});
  for (const contract::product::FilmVar& plane : vars) {
    rest_.push_back({
        .rest = std::as_bytes(std::span<const float>(plane.pixels)),
        .pixel =
            std::max<std::size_t>(plane.channels.Value(), 1) * sizeof(float),
    });
  }
  SkipSent();
}

std::expected<bool, Error> FilmSender::SendNext(
    transport::Connection& connection) {
  auto sent =
      part_ == Part::kHeader ? SendHeader(connection) : SendChunk(connection);
  part_ = Part::kChunk;
  return sent.transform([&] { return next_ >= rest_.size(); });
}

std::expected<void, Error> FilmSender::SendHeader(
    transport::Connection& connection) const {
  std::uint64_t bytes = 0;
  for (const PlaneBytes& plane : rest_) {
    bytes += plane.rest.size();
  }
  WireWriter head;
  PutProduct(head, product_);
  PutRanges(head, ranges_);
  head.Put(bytes / sizeof(float));
  return SendWritten(connection, MessageKind::kFilmHeader, head);
}

std::expected<void, Error> FilmSender::SendChunk(
    transport::Connection& connection) {
  // A chunk's views may span the end of one plane and the start of the
  // next, but the chunk ends on a pixel. Each view takes the whole pixels of
  // its plane that the room left holds. The chunk ends once the next pixel
  // does not fit. A pixel larger than a whole chunk goes alone. So each
  // chunk carries at least one pixel.
  WireWriter chunk;
  PutProduct(chunk, product_);
  std::uint64_t room = kFilmChunkBytes;
  std::uint64_t put = 0;
  while (next_ < rest_.size()) {
    PlaneBytes& plane = rest_.at(next_);
    const std::uint64_t whole = (room / plane.pixel) * plane.pixel;
    if (whole == 0 && put > 0) {
      break;
    }
    const auto taken = static_cast<std::size_t>(std::min<std::uint64_t>(
        std::max<std::uint64_t>(whole, plane.pixel), plane.rest.size()));
    chunk.PutBytes(plane.rest.first(taken));
    plane.rest = plane.rest.subspan(taken);
    put += taken;
    room -= std::min<std::uint64_t>(room, taken);
    SkipSent();
  }
  return SendWritten(connection, MessageKind::kFilmChunk, chunk);
}

void FilmSender::SkipSent() {
  while (next_ < rest_.size() && rest_.at(next_).rest.empty()) {
    ++next_;
  }
}

std::expected<RunMessage, Error> ReadRun(std::span<const std::byte> payload) {
  WireReader wire(payload);
  RunMessage run;
  run.scene = wire.GetString();
  run.settings = wire.GetString();
  run.kind = wire.GetEnum(contract::metric::DeviceKind::kGpu);
  const std::uint64_t frames = wire.GetCount(kTimeCodeBytes);
  for (std::uint64_t index = 0; index < frames && !wire.HasFailed(); ++index) {
    run.time_codes.push_back(GetTimeCode(wire));
  }
  run.current_frame = wire.Get<base::quantity::FrameIndex>();
  return Whole(wire, std::move(run), MessageKind::kRun);
}

std::expected<NodeReady, Error> ReadReady(std::span<const std::byte> payload) {
  WireReader wire(payload);
  NodeReady ready;
  const std::uint64_t devices = wire.GetCount(kDeviceBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    NodeDevice& device = ready.devices.emplace_back();
    device.name = wire.GetString();
    device.kind = wire.GetEnum(contract::metric::DeviceKind::kGpu);
    device.memory_bytes = GetBytes(wire);
  }
  const std::uint64_t layers = wire.GetCount(kLayerBytes);
  for (std::uint64_t index = 0; index < layers && !wire.HasFailed(); ++index) {
    contract::provenance::LayerDigest& layer =
        ready.identity.layers.emplace_back();
    layer.identifier = wire.GetString();
    layer.sha1 = wire.GetString();
  }
  ready.identity.color_config.source = wire.GetString();
  ready.identity.color_config.sha1 = wire.GetString();
  ready.load_time = GetDuration(wire);
  return Whole(wire, std::move(ready), MessageKind::kReady);
}

std::expected<Refusal, Error> ReadRefusal(std::span<const std::byte> payload) {
  WireReader wire(payload);
  Refusal refusal;
  refusal.reason = wire.GetString();
  return Whole(wire, std::move(refusal), MessageKind::kRefused);
}

std::expected<FrameAnnouncement, Error> ReadFrame(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  FrameAnnouncement frame;
  frame.frame = wire.Get<base::quantity::FrameIndex>();
  frame.time_code = GetTimeCode(wire);
  const std::uint64_t products = wire.GetCount(kStringBytes);
  for (std::uint64_t index = 0; index < products && !wire.HasFailed();
       ++index) {
    frame.products.push_back(wire.GetString());
  }
  const auto has_next = wire.Get<std::uint8_t>();
  const auto next = wire.Get<base::quantity::FrameIndex>();
  if (has_next > 1) {
    wire.Fail();
  }
  if (has_next == 1) {
    frame.next = next;
  }
  return Whole(wire, std::move(frame), MessageKind::kFrame);
}

std::expected<CommittedFrame, Error> ReadCommitted(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  CommittedFrame committed;
  committed.frame = wire.Get<base::quantity::FrameIndex>();
  const std::uint64_t devices = wire.GetCount(kCommitBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    DeviceCommit& device = committed.devices.emplace_back();
    device.fit = wire.GetEnum(DeviceFit::kSatOut);
    device.held_bytes = GetBytes(wire);
  }
  const std::uint64_t views = wire.GetCount(kViewBytes);
  for (std::uint64_t index = 0; index < views && !wire.HasFailed(); ++index) {
    ProductView& view = committed.views.emplace_back();
    view.world_to_camera =
        GetTransform<base::math::World, base::math::Camera>(wire);
    view.world_to_ndc =
        base::math::Projectiond<base::math::World>::FromRows(GetMatrix(wire));
    view.file_pixel_aspect_ratio = wire.Get<float>();
  }
  return Whole(wire, std::move(committed), MessageKind::kCommitted);
}

std::expected<PassRequest, Error> ReadPassRequest(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  PassRequest request;
  request.frame = wire.Get<base::quantity::FrameIndex>();
  return Whole(wire, request, MessageKind::kBlockRequest);
}

std::expected<PassBlock, Error> ReadBlock(std::span<const std::byte> payload) {
  WireReader wire(payload);
  PassBlock block;
  block.product = GetProduct(wire);
  block.passes.first = wire.Get<base::quantity::PassIndex>();
  block.passes.end = wire.Get<base::quantity::PassIndex>();
  block.film_interval = GetDuration(wire);
  // T must be above 0. Otherwise the render node would send a film after
  // every batch.
  if (block.passes.end < block.passes.first ||
      block.film_interval <= std::chrono::nanoseconds::zero()) {
    wire.Fail();
  }
  return Whole(wire, block, MessageKind::kBlock);
}

std::expected<FilmReady, Error> ReadFilmReady(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  const FilmReady ready{.product = GetProduct(wire)};
  return Whole(wire, ready, MessageKind::kFilmReady);
}

std::expected<FilmGrant, Error> ReadFilmGrant(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  const FilmGrant grant{.product = GetProduct(wire)};
  return Whole(wire, grant, MessageKind::kFilmSend);
}

std::expected<PassesLost, Error> ReadPassesLost(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  PassesLost lost;
  lost.product = GetProduct(wire);
  lost.ranges = GetRanges(wire);
  lost.finished = wire.GetPasses();
  if (lost.finished > lost.ranges.passes()) {
    wire.Fail();
  }
  return Whole(wire, std::move(lost), MessageKind::kPassesLost);
}

std::expected<NodeBye, Error> ReadBye(std::span<const std::byte> payload) {
  WireReader wire(payload);
  NodeBye bye;
  bye.cause = wire.GetEnum(LeaveCause::kOtherKind);
  bye.reason = wire.GetString();
  bye.message = wire.GetString();
  const auto has_figures = wire.Get<std::uint8_t>();
  if (has_figures > 1) {
    wire.Fail();
  } else if (has_figures == 1) {
    bye.figures = GetFigures(wire);
  }
  return Whole(wire, std::move(bye), MessageKind::kBye);
}

std::expected<RenderNodeFigures, Error> ReadFigures(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  RenderNodeFigures figures = GetFigures(wire);
  return Whole(wire, std::move(figures), MessageKind::kFigures);
}

std::expected<NodeHeartbeat, Error> ReadHeartbeat(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  NodeHeartbeat heartbeat;
  heartbeat.frame = wire.Get<base::quantity::FrameIndex>();
  const std::uint64_t products = wire.GetCount(kCountBytes);
  for (std::uint64_t index = 0; index < products && !wire.HasFailed();
       ++index) {
    heartbeat.finished.push_back(wire.GetPasses());
  }
  const std::uint64_t devices = wire.GetCount(kLiveFiguresBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    heartbeat.devices.push_back(GetLiveFigures(wire));
  }
  heartbeat.sampled_disk = GetOptionalDuration(wire);
  heartbeat.sampled_network = GetOptionalDuration(wire);
  return Whole(wire, std::move(heartbeat), MessageKind::kHeartbeat);
}

std::expected<FilmHead, Error> ReadFilmHead(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  FilmHead head;
  head.product = GetProduct(wire);
  head.ranges = GetRanges(wire);
  head.floats = wire.Get<contract::film::FilmFloatCount>();
  return Whole(wire, std::move(head), MessageKind::kFilmHeader);
}

std::expected<FilmChunk, Error> ReadFilmChunk(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  FilmChunk chunk;
  chunk.product = GetProduct(wire);
  chunk.bytes = wire.rest();
  if (wire.HasFailed() || chunk.bytes.size() % sizeof(float) != 0) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument, "a malformed film chunk message"));
  }
  return chunk;
}

}  // namespace umbra::network::protocol
