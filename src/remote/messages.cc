// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the messages of src/remote/messages.h are written and read.
//
// 1. Each writer puts its fields in the order the table of the header
//    gives, every struct member by member (src/remote/wire.h); durations
//    cross as nanoseconds, enums as their underlying numbers, a var as its
//    source and its channels, a batch of passes as its first and its end.
// 2. Each reader takes them in the same order, checks each enum against its
//    last enumerator, and refuses a payload that fails a read or holds
//    bytes after the message.

#include "messages.h"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <mutex>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/thread_setup.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/workers.h"
#include "wire.h"

namespace umbra::remote::internal {

namespace {

using core::Error;
using core::ErrorCode;

// `value` when `reader` read the whole payload as one message of `kind`, and
// an error naming the kind otherwise.
template <typename T>
std::expected<T, Error> Checked(const WireReader& reader,
                                cluster::MessageKind kind, T value) {
  if (reader.HasFailed() || !reader.rest().empty()) {
    return std::unexpected(Error(
        ErrorCode::kOutOfRange, std::format("a {} message does not read as one",
                                            cluster::MessageKindName(kind))));
  }
  return value;
}

void WriteImage(const device::Image& image, WireWriter& out) {
  out.Put(image.resolution.at(0));
  out.Put(image.resolution.at(1));
  out.Put(image.window.x_min);
  out.Put(image.window.y_min);
  out.Put(image.window.x_end);
  out.Put(image.window.y_end);
  out.Put(image.pixel_aspect_ratio);
  out.Put(image.aspect_ratio_conform_policy);
}

// Writes `batch`: its first pass, then its end.
void WriteBatch(const device::PassBatch& batch, WireWriter& out) {
  out.Put(batch.first);
  out.Put(batch.end);
}

// The bytes WriteBatch writes for a batch.
constexpr std::uint64_t kBatchBytes = 2 * sizeof(std::uint32_t);

// The next batch, as WriteBatch wrote it.
device::PassBatch ReadBatch(WireReader& reader) {
  return {
      .first = reader.Get<std::uint32_t>(),
      .end = reader.Get<std::uint32_t>(),
  };
}

device::Image ReadImage(WireReader& reader) {
  device::Image image;
  image.resolution = {reader.Get<std::int32_t>(), reader.Get<std::int32_t>()};
  image.window.x_min = reader.Get<std::int32_t>();
  image.window.y_min = reader.Get<std::int32_t>();
  image.window.x_end = reader.Get<std::int32_t>();
  image.window.y_end = reader.Get<std::int32_t>();
  image.pixel_aspect_ratio = reader.Get<float>();
  image.aspect_ratio_conform_policy =
      reader.GetEnum(device::AspectRatioConformPolicy::kAdjustPixelAspectRatio);
  return image;
}

}  // namespace

std::expected<void, Error> SendWritten(cluster::Connection& connection,
                                       cluster::MessageKind kind,
                                       WireWriter& payload) {
  return connection.SendParts(kind, payload.parts());
}

std::expected<void, Error> SendEmpty(cluster::Connection& connection,
                                     cluster::MessageKind kind) {
  return connection.Send(kind, {});
}

namespace {

// Sends a heartbeat on `control`; one not sent is logged at debug level
// only, since the connection's reader finds it closed.
void SendHeartbeat(cluster::Connection& control) {
  if (auto sent = SendEmpty(control, cluster::MessageKind::kHeartbeat);
      !sent.has_value()) {
    UMBRA_LOG_DEBUG(kCluster, "a heartbeat not sent: {}",
                    sent.error().message());
  }
}

}  // namespace

void SendHeartbeats(
    const std::stop_token& stop,
    const std::function<std::vector<cluster::Connection*>()>& controls,
    const Clock& clock) {
  core::ConfigureThread("heartbeat");
  // An interruptible sleep: it wakes when kPoll passes, or at once when
  // `stop` is requested. The beats follow `clock`, a test's own included.
  std::mutex sleeping;
  std::condition_variable_any wake;
  std::unique_lock lock(sleeping);
  auto next = clock() + kHeartbeatInterval;
  while (!wake.wait_for(lock, stop, kPoll, [] { return false; }) &&
         !stop.stop_requested()) {
    if (clock() < next) {
      continue;
    }
    for (cluster::Connection* control : controls()) {
      SendHeartbeat(*control);
    }
    next = clock() + kHeartbeatInterval;
  }
}

void WriteJoin(const JoinMessage& join, WireWriter& out) {
  out.PutString(join.host);
  out.Put<std::uint64_t>(join.devices.size());
  for (const std::string& device : join.devices) {
    out.PutString(device);
  }
}

std::expected<JoinMessage, Error> ReadJoin(std::span<const std::byte> payload) {
  WireReader reader(payload);
  JoinMessage join;
  join.host = reader.GetString();
  const std::uint64_t count = reader.GetCount(sizeof(std::uint64_t));
  for (std::uint64_t index = 0; index < count && !reader.HasFailed(); ++index) {
    join.devices.push_back(reader.GetString());
  }
  return Checked(reader, cluster::MessageKind::kJoin, std::move(join));
}

void WriteCommitted(const CommittedMessage& committed, WireWriter& out) {
  out.Put<std::int64_t>(committed.work.count());
  out.Put(committed.held_bytes);
}

std::expected<CommittedMessage, Error> ReadCommitted(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  CommittedMessage committed;
  committed.work = std::chrono::nanoseconds(reader.Get<std::int64_t>());
  committed.held_bytes = reader.Get<std::uint64_t>();
  return Checked(reader, cluster::MessageKind::kCommitted, committed);
}

void WriteChangeSetHeader(const ChangeSetHeader& header, WireWriter& out) {
  out.Put(header.frame);
  out.Put(header.commit);
}

std::expected<ChangeSetMessage, Error> ReadChangeSetHeader(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  ChangeSetMessage message;
  message.header.frame = reader.Get<std::uint32_t>();
  message.header.commit = reader.GetEnum(CommitWhen::kAtOnce);
  if (reader.HasFailed()) {
    return std::unexpected(Error(ErrorCode::kOutOfRange,
                                 "a change set message does not read as one"));
  }
  message.changes = reader.rest();
  return message;
}

void WriteProduct(std::uint32_t product, std::uint32_t frame_number,
                  const device::FrameParameters& frame, WireWriter& out) {
  out.Put(product);
  out.Put(frame_number);
  out.Put(frame.shutter.open);
  out.Put(frame.shutter.close);
  out.Put(frame.camera);
  WriteImage(frame.image, out);
  out.Put(frame.motion_blur);
  out.Put(frame.depth_of_field);
  out.Put(frame.samples_per_pixel);
  out.Put<std::uint64_t>(frame.vars.size());
  for (const device::FilmVar& var : frame.vars) {
    out.Put(var.source);
    out.Put(var.channels);
  }
}

std::expected<ProductMessage, Error> ReadProduct(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  ProductMessage message;
  message.product = reader.Get<std::uint32_t>();
  message.frame_number = reader.Get<std::uint32_t>();
  device::FrameParameters& frame = message.frame;
  frame.shutter.open = reader.Get<double>();
  frame.shutter.close = reader.Get<double>();
  frame.camera = reader.Get<device::CameraId>();
  frame.image = ReadImage(reader);
  frame.motion_blur = reader.GetEnum(device::MotionBlur::kDisabled);
  frame.depth_of_field = reader.GetEnum(device::DepthOfField::kDisabled);
  frame.samples_per_pixel = reader.Get<std::uint32_t>();
  const std::uint64_t count =
      reader.GetCount(sizeof(device::VarSource) + sizeof(std::uint32_t));
  for (std::uint64_t index = 0; index < count && !reader.HasFailed(); ++index) {
    device::FilmVar var;
    var.source = reader.GetEnum(device::VarSource::kAlbedo);
    var.channels = reader.Get<std::uint32_t>();
    message.vars.push_back(var);
  }
  return Checked(reader, cluster::MessageKind::kProduct, std::move(message));
}

void WriteBlockRequest(const BlockRequest& request, WireWriter& out) {
  out.Put(request.product);
  out.Put(request.wanted);
  out.Put(request.taken);
}

std::expected<BlockRequest, Error> ReadBlockRequest(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  BlockRequest request;
  request.product = reader.Get<std::uint32_t>();
  request.wanted = reader.Get<std::uint32_t>();
  request.taken = reader.Get<std::uint64_t>();
  return Checked(reader, cluster::MessageKind::kBlockRequest, request);
}

void WriteBlock(const BlockMessage& block, WireWriter& out) {
  out.Put(block.product);
  WriteBatch(block.block, out);
}

std::expected<BlockMessage, Error> ReadBlock(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  BlockMessage block;
  block.product = reader.Get<std::uint32_t>();
  block.block = ReadBatch(reader);
  return Checked(reader, cluster::MessageKind::kBlock, block);
}

void WriteFilm(const FilmHeader& header, std::span<const float> means,
               WireWriter& out) {
  out.Put(header.product);
  out.Put(header.passes);
  out.Put(static_cast<std::int64_t>(header.work.count()));
  out.Put<std::uint64_t>(header.rendering.size());
  for (const std::chrono::nanoseconds rendering : header.rendering) {
    out.Put<std::int64_t>(rendering.count());
  }
  out.Put(header.floats);
  out.PutBytes(std::as_bytes(means));
}

std::expected<FilmMessage, Error> ReadFilm(std::span<const std::byte> payload) {
  WireReader reader(payload);
  FilmMessage film;
  film.header.product = reader.Get<std::uint32_t>();
  film.header.passes = reader.Get<std::uint64_t>();
  film.header.work = std::chrono::nanoseconds(reader.Get<std::int64_t>());
  const std::uint64_t devices = reader.GetCount(sizeof(std::int64_t));
  for (std::uint64_t index = 0; index < devices && !reader.HasFailed();
       ++index) {
    film.header.rendering.emplace_back(reader.Get<std::int64_t>());
  }
  film.header.floats = reader.Get<std::uint64_t>();
  // The means are the rest of the payload, read in place.
  film.means = reader.rest();
  if (reader.HasFailed() ||
      film.means.size() / sizeof(float) != film.header.floats ||
      film.means.size() % sizeof(float) != 0) {
    return std::unexpected(
        Error(ErrorCode::kOutOfRange, "a film message does not read as one"));
  }
  return film;
}

void WriteFilmRequest(const FilmRequest& request, WireWriter& out) {
  out.Put(request.product);
  out.Put(request.request);
}

std::expected<FilmRequest, Error> ReadFilmRequest(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  FilmRequest request;
  request.product = reader.Get<std::uint32_t>();
  request.request = reader.Get<std::uint64_t>();
  return Checked(reader, cluster::MessageKind::kFilmRequest, request);
}

void WriteFilmCopy(const FilmCopyHeader& header, std::span<const float> means,
                   WireWriter& out) {
  out.Put(header.product);
  out.Put(header.request);
  out.Put<std::uint64_t>(header.ranges.size());
  for (const device::PassBatch& range : header.ranges) {
    WriteBatch(range, out);
  }
  out.Put(header.floats);
  out.PutBytes(std::as_bytes(means));
}

std::expected<FilmCopyMessage, Error> ReadFilmCopy(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  FilmCopyMessage copy;
  copy.header.product = reader.Get<std::uint32_t>();
  copy.header.request = reader.Get<std::uint64_t>();
  const std::uint64_t count = reader.GetCount(kBatchBytes);
  for (std::uint64_t index = 0; index < count && !reader.HasFailed(); ++index) {
    copy.header.ranges.push_back(ReadBatch(reader));
  }
  copy.header.floats = reader.Get<std::uint64_t>();
  // The means are the rest of the payload, read in place.
  copy.means = reader.rest();
  if (reader.HasFailed() ||
      copy.means.size() / sizeof(float) != copy.header.floats ||
      copy.means.size() % sizeof(float) != 0) {
    return std::unexpected(Error(ErrorCode::kOutOfRange,
                                 "a film copy message does not read as one"));
  }
  return copy;
}

void WriteLeave(const LeaveMessage& leave, WireWriter& out) {
  out.Put(leave.product);
  out.Put(leave.taken);
  out.Put<std::uint64_t>(leave.returned.size());
  for (const device::PassBatch& batch : leave.returned) {
    WriteBatch(batch, out);
  }
}

std::expected<LeaveMessage, Error> ReadLeave(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  LeaveMessage leave;
  leave.product = reader.Get<std::uint32_t>();
  leave.taken = reader.Get<std::uint64_t>();
  const std::uint64_t count = reader.GetCount(kBatchBytes);
  for (std::uint64_t index = 0; index < count && !reader.HasFailed(); ++index) {
    leave.returned.push_back(ReadBatch(reader));
  }
  return Checked(reader, cluster::MessageKind::kLeave, std::move(leave));
}

void WriteFailure(std::string_view message, WireWriter& out) {
  out.PutString(message);
}

std::expected<std::string, Error> ReadFailure(
    std::span<const std::byte> payload) {
  WireReader reader(payload);
  std::string message = reader.GetString();
  return Checked(reader, cluster::MessageKind::kFailure, std::move(message));
}

}  // namespace umbra::remote::internal
