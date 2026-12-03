// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the messages of a render node's run are laid out, field by field, in
// the order their structs declare them (include/umbra/remote/protocol.h).
//
// 1. A string is its length, 64 bits, then its bytes; a list is its count,
//    64 bits, then its items; an optional time code is a byte, 1 when it
//    holds one, then the double, or 0 alone.
// 2. A partial film's planes go out as views of the merged film, cut into
//    chunks at kFilmChunkBytes, a chunk crossing from one plane into the
//    next: the receiver sees one stream of floats, as the film lays it out.
//    FilmSender sends one message per call, so that its caller may send
//    others between two chunks.
// 3. A reader fails the whole message as soon as one field does not read,
//    or when bytes are left over.

#include "umbra/remote/protocol.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/render/stage_identity.h"
#include "wire.h"

namespace umbra::remote {
namespace {

using internal::WireReader;
using internal::WireWriter;
using ::umbra::cluster::MessageKind;
using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The bytes on the wire of the fields whose count a list of them reads:
// a pass range is two 32-bit numbers.
constexpr std::uint64_t kRangeBytes = 8;
// Of a device: its name's length, its kind and its memory, at least.
constexpr std::uint64_t kDeviceBytes = 8 + 1 + 8;
// Of a string: its length, at least.
constexpr std::uint64_t kStringBytes = 8;
// Of a time code: its flag, at least.
constexpr std::uint64_t kTimeCodeBytes = 1;
// Of a layer's digest: its identifier's length and its SHA-1's, at least.
constexpr std::uint64_t kLayerBytes = 2 * kStringBytes;
// Of a device's commit: its fit and its bytes held.
constexpr std::uint64_t kCommitBytes = 1 + 8;
// Of a count of passes.
constexpr std::uint64_t kCountBytes = 8;

// Sends `payload` as a message of `kind` on `connection`.
std::expected<void, Error> SendWritten(cluster::Connection& connection,
                                       MessageKind kind, WireWriter& payload) {
  return connection.SendParts(kind, payload.parts());
}

void PutTimeCode(WireWriter& out, const std::optional<double>& time_code) {
  out.Put<std::uint8_t>(time_code.has_value() ? 1 : 0);
  if (time_code.has_value()) {
    out.Put(*time_code);
  }
}

std::optional<double> GetTimeCode(WireReader& wire) {
  const auto has = wire.Get<std::uint8_t>();
  if (has > 1) {
    wire.Fail();
    return std::nullopt;
  }
  return has == 1 ? std::optional(wire.Get<double>()) : std::nullopt;
}

void PutProduct(WireWriter& out, ProductFrame product) {
  out.Put(product.frame);
  out.Put(product.product);
}

ProductFrame GetProduct(WireReader& wire) {
  ProductFrame product;
  product.frame = wire.Get<std::uint32_t>();
  product.product = wire.Get<std::uint32_t>();
  return product;
}

// `value`, read from `wire`, unless it failed or left bytes over: fails then
// with kInvalidArgument, naming the message's `kind`.
template <typename T>
std::expected<T, Error> Whole(const WireReader& wire, T value,
                              MessageKind kind) {
  if (wire.HasFailed() || !wire.rest().empty()) {
    return std::unexpected(Error(
        ErrorCode::kInvalidArgument,
        std::format("a malformed {} message", cluster::MessageKindName(kind))));
  }
  return value;
}

}  // namespace

std::expected<void, Error> Send(cluster::Connection& connection,
                                const RunMessage& run) {
  WireWriter out;
  out.PutString(run.scene);
  out.PutString(run.settings);
  out.Put<std::uint64_t>(run.time_codes.size());
  for (const std::optional<double>& time_code : run.time_codes) {
    PutTimeCode(out, time_code);
  }
  out.Put(run.film_interval.count());
  out.Put(run.current_frame);
  return SendWritten(connection, MessageKind::kRun, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const NodeJoin& join) {
  WireWriter out;
  out.PutString(join.host);
  out.Put<std::uint64_t>(join.devices.size());
  for (const NodeDevice& device : join.devices) {
    out.PutString(device.name);
    out.Put(device.kind);
    out.Put(device.memory_bytes);
  }
  out.Put<std::uint64_t>(join.identity.layers.size());
  for (const render::LayerDigest& layer : join.identity.layers) {
    out.PutString(layer.identifier);
    out.PutString(layer.sha1);
  }
  out.PutString(join.identity.color_config.source);
  out.PutString(join.identity.color_config.sha1);
  out.Put<std::int64_t>(join.load_time.count());
  return SendWritten(connection, MessageKind::kJoin, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const Refusal& refusal) {
  WireWriter out;
  out.PutString(refusal.reason);
  return SendWritten(connection, MessageKind::kRefused, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const FrameAnnouncement& frame) {
  WireWriter out;
  out.Put(frame.frame);
  PutTimeCode(out, frame.time_code);
  out.Put<std::uint64_t>(frame.products.size());
  for (const std::string& product : frame.products) {
    out.PutString(product);
  }
  return SendWritten(connection, MessageKind::kFrame, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const CommittedFrame& committed) {
  WireWriter out;
  out.Put(committed.frame);
  out.Put<std::uint64_t>(committed.devices.size());
  for (const DeviceCommit& device : committed.devices) {
    out.Put(device.fit);
    out.Put(device.held_bytes);
  }
  return SendWritten(connection, MessageKind::kCommitted, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const PassRequest& request) {
  WireWriter out;
  out.Put(request.frame);
  return SendWritten(connection, MessageKind::kBlockRequest, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const PassBlock& block) {
  WireWriter out;
  PutProduct(out, block.product);
  out.Put(block.passes.first);
  out.Put(block.passes.end);
  return SendWritten(connection, MessageKind::kBlock, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const FilmReady& ready) {
  WireWriter out;
  PutProduct(out, ready.product);
  return SendWritten(connection, MessageKind::kFilmReady, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const FilmGrant& grant) {
  WireWriter out;
  PutProduct(out, grant.product);
  return SendWritten(connection, MessageKind::kFilmSend, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const NodeLeave& leave) {
  WireWriter out;
  out.PutString(leave.reason);
  out.PutString(leave.message);
  return SendWritten(connection, MessageKind::kLeave, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const NodeHeartbeat& heartbeat) {
  WireWriter out;
  out.Put(heartbeat.frame);
  out.Put<std::uint64_t>(heartbeat.finished.size());
  for (const std::uint64_t finished : heartbeat.finished) {
    out.Put(finished);
  }
  return SendWritten(connection, MessageKind::kHeartbeat, out);
}

FilmSender::FilmSender(ProductFrame product, device::PassRanges ranges,
                       std::span<const device::FilmVar> planes)
    : product_(product), ranges_(std::move(ranges)) {
  for (const device::FilmVar& plane : planes) {
    rest_.push_back(std::as_bytes(std::span<const float>(plane.pixels)));
  }
  SkipSent();
}

std::expected<bool, Error> FilmSender::SendNext(
    cluster::Connection& connection) {
  auto sent =
      part_ == Part::kHeader ? SendHeader(connection) : SendChunk(connection);
  part_ = Part::kChunk;
  return sent.transform([&] { return next_ >= rest_.size(); });
}

std::expected<void, Error> FilmSender::SendHeader(
    cluster::Connection& connection) const {
  std::uint64_t bytes = 0;
  for (const std::span<const std::byte>& plane : rest_) {
    bytes += plane.size();
  }
  WireWriter head;
  PutProduct(head, product_);
  head.Put<std::uint64_t>(ranges_.ranges().size());
  for (const device::PassBatch& range : ranges_.ranges()) {
    head.Put(range.first);
    head.Put(range.end);
  }
  head.Put(bytes / sizeof(float));
  return SendWritten(connection, MessageKind::kFilmHeader, head);
}

std::expected<void, Error> FilmSender::SendChunk(
    cluster::Connection& connection) {
  // A chunk's views may span the end of one plane and the start of the
  // next.
  WireWriter chunk;
  PutProduct(chunk, product_);
  std::uint64_t room = kFilmChunkBytes;
  while (room > 0 && next_ < rest_.size()) {
    std::span<const std::byte>& bytes = rest_.at(next_);
    const auto taken =
        static_cast<std::size_t>(std::min<std::uint64_t>(room, bytes.size()));
    chunk.PutBytes(bytes.first(taken));
    bytes = bytes.subspan(taken);
    room -= taken;
    SkipSent();
  }
  return SendWritten(connection, MessageKind::kFilmChunk, chunk);
}

void FilmSender::SkipSent() {
  while (next_ < rest_.size() && rest_.at(next_).empty()) {
    ++next_;
  }
}

std::expected<void, Error> SendFilm(cluster::Connection& connection,
                                    ProductFrame product,
                                    const device::PassRanges& ranges,
                                    std::span<const device::FilmVar> planes) {
  FilmSender film(product, ranges, planes);
  while (true) {
    const auto sent = film.SendNext(connection);
    if (!sent.has_value()) {
      return std::unexpected(sent.error());
    }
    if (*sent) {
      return {};
    }
  }
}

std::expected<RunMessage, Error> ReadRun(std::span<const std::byte> payload) {
  WireReader wire(payload);
  RunMessage run;
  run.scene = wire.GetString();
  run.settings = wire.GetString();
  const std::uint64_t frames = wire.GetCount(kTimeCodeBytes);
  for (std::uint64_t index = 0; index < frames && !wire.HasFailed(); ++index) {
    run.time_codes.push_back(GetTimeCode(wire));
  }
  run.film_interval = std::chrono::duration<double>(wire.Get<double>());
  run.current_frame = wire.Get<std::uint32_t>();
  return Whole(wire, std::move(run), MessageKind::kRun);
}

std::expected<NodeJoin, Error> ReadJoin(std::span<const std::byte> payload) {
  WireReader wire(payload);
  NodeJoin join;
  join.host = wire.GetString();
  const std::uint64_t devices = wire.GetCount(kDeviceBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    NodeDevice& device = join.devices.emplace_back();
    device.name = wire.GetString();
    device.kind = wire.GetEnum(device::DeviceKind::kGpu);
    device.memory_bytes = wire.Get<std::uint64_t>();
  }
  const std::uint64_t layers = wire.GetCount(kLayerBytes);
  for (std::uint64_t index = 0; index < layers && !wire.HasFailed(); ++index) {
    render::LayerDigest& layer = join.identity.layers.emplace_back();
    layer.identifier = wire.GetString();
    layer.sha1 = wire.GetString();
  }
  join.identity.color_config.source = wire.GetString();
  join.identity.color_config.sha1 = wire.GetString();
  join.load_time = std::chrono::nanoseconds(wire.Get<std::int64_t>());
  return Whole(wire, std::move(join), MessageKind::kJoin);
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
  frame.frame = wire.Get<std::uint32_t>();
  frame.time_code = GetTimeCode(wire);
  const std::uint64_t products = wire.GetCount(kStringBytes);
  for (std::uint64_t index = 0; index < products && !wire.HasFailed();
       ++index) {
    frame.products.push_back(wire.GetString());
  }
  return Whole(wire, std::move(frame), MessageKind::kFrame);
}

std::expected<CommittedFrame, Error> ReadCommitted(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  CommittedFrame committed;
  committed.frame = wire.Get<std::uint32_t>();
  const std::uint64_t devices = wire.GetCount(kCommitBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    DeviceCommit& device = committed.devices.emplace_back();
    device.fit = wire.GetEnum(DeviceFit::kSatOut);
    device.held_bytes = wire.Get<std::uint64_t>();
  }
  return Whole(wire, std::move(committed), MessageKind::kCommitted);
}

std::expected<PassRequest, Error> ReadPassRequest(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  PassRequest request;
  request.frame = wire.Get<std::uint32_t>();
  return Whole(wire, request, MessageKind::kBlockRequest);
}

std::expected<PassBlock, Error> ReadBlock(std::span<const std::byte> payload) {
  WireReader wire(payload);
  PassBlock block;
  block.product = GetProduct(wire);
  block.passes.first = wire.Get<std::uint32_t>();
  block.passes.end = wire.Get<std::uint32_t>();
  if (block.passes.end < block.passes.first) {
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

std::expected<NodeLeave, Error> ReadLeave(std::span<const std::byte> payload) {
  WireReader wire(payload);
  NodeLeave leave;
  leave.reason = wire.GetString();
  leave.message = wire.GetString();
  return Whole(wire, std::move(leave), MessageKind::kLeave);
}

std::expected<NodeHeartbeat, Error> ReadHeartbeat(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  NodeHeartbeat heartbeat;
  heartbeat.frame = wire.Get<std::uint32_t>();
  const std::uint64_t products = wire.GetCount(kCountBytes);
  for (std::uint64_t index = 0; index < products && !wire.HasFailed();
       ++index) {
    heartbeat.finished.push_back(wire.Get<std::uint64_t>());
  }
  return Whole(wire, std::move(heartbeat), MessageKind::kHeartbeat);
}

std::expected<FilmHead, Error> ReadFilmHead(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  FilmHead head;
  head.product = GetProduct(wire);
  const std::uint64_t ranges = wire.GetCount(kRangeBytes);
  head.ranges.Reserve(static_cast<std::size_t>(ranges));
  for (std::uint64_t index = 0; index < ranges && !wire.HasFailed(); ++index) {
    const device::PassBatch range{
        .first = wire.Get<std::uint32_t>(),
        .end = wire.Get<std::uint32_t>(),
    };
    if (range.end <= range.first) {
      wire.Fail();
      break;
    }
    head.ranges.Add(range);
  }
  head.floats = wire.Get<std::uint64_t>();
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

}  // namespace umbra::remote
