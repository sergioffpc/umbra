// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the messages of a render node's run are laid out, field by field, in
// the order their structs declare them (include/umbra/remote/protocol.h).
//
// 1. A string is its length, 64 bits, then its bytes; a list is its count,
//    64 bits, then its items; an optional time code is a byte, 1 when it
//    holds one, then the double, or 0 alone.
// 2. A partial film's planes, its count plane first, go out as views of the
//    merged film, cut into chunks of at most kFilmChunkBytes, each ending
//    on a pixel of the plane it ends in, a chunk crossing from one plane
//    into the next: the receiver sees one stream of floats, as the film
//    lays it out.
//    FilmSender sends one message per call, so that its caller may send
//    others between two chunks.
// 3. A reader fails the whole message as soon as one field does not read,
//    or when bytes are left over.
// 4. A render node's figures go struct by struct, member by member, in the
//    order of include/umbra/remote/render_node_figures.h and of the frame
//    statistics' structs they hold: an optional is a byte, 1 when it holds
//    a value, then the value; a time is its seconds as a double. kLeave
//    carries them after its message, as an optional.

#include "umbra/remote/protocol.h"

#include <Imath/ImathMatrix.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/core/io_wait.h"
#include "umbra/core/system_figures.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"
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
// Of a product's view: two 4x4 matrices of doubles and a float.
constexpr std::uint64_t kViewBytes = (2 * 16 * 8) + 4;
// Of a count of passes.
constexpr std::uint64_t kCountBytes = 8;
// Of a device's figures: its name's length, its fit, its commit's nine
// numbers, its products' count and its waiting, at least.
constexpr std::uint64_t kDeviceFiguresBytes =
    std::uint64_t{8} + 1 + (std::uint64_t{9} * 8) + 8 + 8;
// Of a device's render of a product: its passes and two times.
constexpr std::uint64_t kProductFiguresBytes = std::uint64_t{3} * 8;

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

// A 4x4 matrix: its sixteen doubles, row after row.
void PutMatrix(WireWriter& out, const Imath::M44d& matrix) {
  for (const auto& row : std::span(matrix.x)) {
    for (const double value : std::span(row)) {
      out.Put(value);
    }
  }
}

Imath::M44d GetMatrix(WireReader& wire) {
  Imath::M44d matrix;
  for (auto& row : std::span(matrix.x)) {
    for (double& value : std::span(row)) {
      value = wire.Get<double>();
    }
  }
  return matrix;
}

// A time of the figures: its seconds.
void PutTime(WireWriter& out, std::chrono::duration<double> time) {
  out.Put(time.count());
}

std::chrono::duration<double> GetTime(WireReader& wire) {
  return std::chrono::duration<double>(wire.Get<double>());
}

// An optional value of a number type: a byte, 1 when it holds one, then
// the value.
template <typename T>
void PutOptional(WireWriter& out, const std::optional<T>& value) {
  out.Put<std::uint8_t>(value.has_value() ? 1 : 0);
  if (value.has_value()) {
    out.Put(*value);
  }
}

template <typename T>
std::optional<T> GetOptional(WireReader& wire) {
  const auto has = wire.Get<std::uint8_t>();
  if (has > 1) {
    wire.Fail();
    return std::nullopt;
  }
  return has == 1 ? std::optional(wire.Get<T>()) : std::nullopt;
}

// An optional time.
void PutOptionalTime(WireWriter& out,
                     const std::optional<std::chrono::duration<double>>& time) {
  PutOptional(out, time.has_value() ? std::optional(time->count())
                                    : std::optional<double>());
}

std::optional<std::chrono::duration<double>> GetOptionalTime(WireReader& wire) {
  const std::optional<double> seconds = GetOptional<double>(wire);
  return seconds.has_value()
             ? std::optional(std::chrono::duration<double>(*seconds))
             : std::nullopt;
}

void PutIo(WireWriter& out, const core::IoFigures& figures) {
  PutOptionalTime(out, figures.blocked);
  out.Put(figures.major_faults);
  out.Put(figures.read_bytes);
  out.Put(figures.written_bytes);
}

core::IoFigures GetIo(WireReader& wire) {
  core::IoFigures figures;
  figures.blocked = GetOptionalTime(wire);
  figures.major_faults = wire.Get<std::uint64_t>();
  figures.read_bytes = wire.Get<std::uint64_t>();
  figures.written_bytes = wire.Get<std::uint64_t>();
  return figures;
}

void PutLoad(WireWriter& out, const render::LoadStatistics& load) {
  PutTime(out, load.time);
  out.Put(load.layers);
  out.Put(load.prims);
  out.Put(load.layer_bytes);
  out.Put(load.fileless_layers);
  PutIo(out, load.io);
}

render::LoadStatistics GetLoad(WireReader& wire) {
  render::LoadStatistics load;
  load.time = GetTime(wire);
  load.layers = wire.Get<std::uint64_t>();
  load.prims = wire.Get<std::uint64_t>();
  load.layer_bytes = wire.Get<std::uint64_t>();
  load.fileless_layers = wire.Get<std::uint64_t>();
  load.io = GetIo(wire);
  return load;
}

void PutSync(WireWriter& out, const render::SyncStatistics& sync) {
  PutTime(out, sync.time);
  out.Put(sync.prims);
  out.Put(sync.triangles);
  out.Put(sync.host_copy_bytes);
  const render::HostCopyStatistics& copies = sync.host_copies;
  for (const std::uint64_t bytes : {
           copies.points,
           copies.indices,
           copies.primvars,
           copies.instances,
           copies.materials,
           copies.lights,
           copies.cameras,
       }) {
    out.Put(bytes);
  }
  for (const render::PrimSyncStatistics& type : sync.prim_types) {
    out.Put(type.prims);
    PutTime(out, type.work);
  }
  const render::DicingStatistics& dicing = sync.dicing;
  out.Put(dicing.meshes);
  PutTime(out, dicing.work);
  PutTime(out, dicing.wall);
  PutTime(out, dicing.cpu);
  out.Put(dicing.cage_triangles);
  out.Put(dicing.triangles);
}

render::SyncStatistics GetSync(WireReader& wire) {
  render::SyncStatistics sync;
  sync.time = GetTime(wire);
  sync.prims = wire.Get<std::uint64_t>();
  sync.triangles = wire.Get<std::uint64_t>();
  sync.host_copy_bytes = wire.Get<std::uint64_t>();
  render::HostCopyStatistics& copies = sync.host_copies;
  for (std::uint64_t* const bytes : {
           &copies.points,
           &copies.indices,
           &copies.primvars,
           &copies.instances,
           &copies.materials,
           &copies.lights,
           &copies.cameras,
       }) {
    *bytes = wire.Get<std::uint64_t>();
  }
  for (render::PrimSyncStatistics& type : sync.prim_types) {
    type.prims = wire.Get<std::uint64_t>();
    type.work = GetTime(wire);
  }
  render::DicingStatistics& dicing = sync.dicing;
  dicing.meshes = wire.Get<std::uint64_t>();
  dicing.work = GetTime(wire);
  dicing.wall = GetTime(wire);
  dicing.cpu = GetTime(wire);
  dicing.cage_triangles = wire.Get<std::uint64_t>();
  dicing.triangles = wire.Get<std::uint64_t>();
  return sync;
}

void PutCommit(WireWriter& out, const device::CommitFigures& commit) {
  out.Put(commit.held_bytes);
  out.Put(commit.copied_bytes);
  PutTime(out, commit.copy_time);
  out.Put(commit.structures_kept);
  out.Put(commit.structures_refit);
  out.Put(commit.structures_rebuilt);
  PutTime(out, commit.structures_time);
  out.Put(commit.top_level_instances);
  PutTime(out, commit.top_level_time);
}

device::CommitFigures GetCommit(WireReader& wire) {
  device::CommitFigures commit;
  commit.held_bytes = wire.Get<std::uint64_t>();
  commit.copied_bytes = wire.Get<std::uint64_t>();
  commit.copy_time = GetTime(wire);
  commit.structures_kept = wire.Get<std::uint64_t>();
  commit.structures_refit = wire.Get<std::uint64_t>();
  commit.structures_rebuilt = wire.Get<std::uint64_t>();
  commit.structures_time = GetTime(wire);
  commit.top_level_instances = wire.Get<std::uint64_t>();
  commit.top_level_time = GetTime(wire);
  return commit;
}

void PutSystem(WireWriter& out, const core::SystemFigures& system) {
  out.Put(system.major_faults);
  PutOptionalTime(out, system.memory_stalled);
  PutOptional(out, system.memory_limit);
  out.Put(system.memory_limit_reached);
  PutOptional(out, system.cpu_limit);
  PutTime(out, system.throttled);
  out.Put(system.cpus);
}

core::SystemFigures GetSystem(WireReader& wire) {
  core::SystemFigures system;
  system.major_faults = wire.Get<std::uint64_t>();
  system.memory_stalled = GetOptionalTime(wire);
  system.memory_limit = GetOptional<std::uint64_t>(wire);
  system.memory_limit_reached = wire.Get<std::uint64_t>();
  system.cpu_limit = GetOptional<double>(wire);
  system.throttled = GetTime(wire);
  system.cpus = wire.Get<std::uint64_t>();
  return system;
}

void PutFigures(WireWriter& out, const RenderNodeFigures& figures) {
  out.Put(figures.frame);
  out.Put<std::uint8_t>(figures.load.has_value() ? 1 : 0);
  if (figures.load.has_value()) {
    PutLoad(out, *figures.load);
  }
  PutSync(out, figures.sync);
  PutTime(out, figures.commit);
  out.Put<std::uint64_t>(figures.devices.size());
  for (const DeviceFigures& device : figures.devices) {
    out.PutString(device.name);
    out.Put(device.fit);
    PutCommit(out, device.commit);
    out.Put<std::uint64_t>(device.products.size());
    for (const DeviceProductFigures& product : device.products) {
      out.Put(product.passes);
      PutTime(out, product.time);
      PutTime(out, product.waiting);
    }
    PutTime(out, device.waiting);
  }
  PutTime(out, figures.film_wait);
  PutOptional(out, figures.send_buffer_ceiling);
  PutTime(out, figures.time);
  out.Put(figures.peak_rss_bytes);
  PutSystem(out, figures.system);
  out.PutString(figures.scene_file_system);
}

DeviceFigures GetDevice(WireReader& wire) {
  DeviceFigures device;
  device.name = wire.GetString();
  device.fit = wire.GetEnum(render::CommitFit::kSatOut);
  device.commit = GetCommit(wire);
  const std::uint64_t products = wire.GetCount(kProductFiguresBytes);
  for (std::uint64_t product = 0; product < products && !wire.HasFailed();
       ++product) {
    DeviceProductFigures& rendered = device.products.emplace_back();
    rendered.passes = wire.Get<std::uint64_t>();
    rendered.time = GetTime(wire);
    rendered.waiting = GetTime(wire);
  }
  device.waiting = GetTime(wire);
  return device;
}

RenderNodeFigures GetFigures(WireReader& wire) {
  RenderNodeFigures figures;
  figures.frame = wire.Get<std::uint32_t>();
  const auto has_load = wire.Get<std::uint8_t>();
  if (has_load > 1) {
    wire.Fail();
  } else if (has_load == 1) {
    figures.load = GetLoad(wire);
  }
  figures.sync = GetSync(wire);
  figures.commit = GetTime(wire);
  const std::uint64_t devices = wire.GetCount(kDeviceFiguresBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    figures.devices.push_back(GetDevice(wire));
  }
  figures.film_wait = GetTime(wire);
  figures.send_buffer_ceiling = GetOptional<std::uint64_t>(wire);
  figures.time = GetTime(wire);
  figures.peak_rss_bytes = wire.Get<std::uint64_t>();
  figures.system = GetSystem(wire);
  figures.scene_file_system = wire.GetString();
  return figures;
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
  out.Put<std::uint64_t>(committed.views.size());
  for (const ProductView& view : committed.views) {
    PutMatrix(out, view.world_to_camera);
    PutMatrix(out, view.world_to_ndc);
    out.Put(view.file_pixel_aspect_ratio);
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
  out.Put(block.film_interval.count());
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
  out.Put<std::uint8_t>(leave.figures.has_value() ? 1 : 0);
  if (leave.figures.has_value()) {
    PutFigures(out, *leave.figures);
  }
  return SendWritten(connection, MessageKind::kLeave, out);
}

std::expected<void, Error> Send(cluster::Connection& connection,
                                const RenderNodeFigures& figures) {
  WireWriter out;
  PutFigures(out, figures);
  return SendWritten(connection, MessageKind::kFigures, out);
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
                       std::span<const float> counts,
                       std::span<const device::FilmVar> vars)
    : product_(product), ranges_(std::move(ranges)) {
  rest_.push_back({.rest = std::as_bytes(counts), .pixel = sizeof(float)});
  for (const device::FilmVar& plane : vars) {
    rest_.push_back({
        .rest = std::as_bytes(std::span<const float>(plane.pixels)),
        .pixel = std::max<std::size_t>(plane.channels, 1) * sizeof(float),
    });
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
  for (const PlaneBytes& plane : rest_) {
    bytes += plane.rest.size();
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
  // next, but end on a pixel: each takes the whole pixels of its plane that
  // the room left holds, and the chunk ends once the next pixel does not
  // fit. A pixel larger than a whole chunk goes alone, so that each chunk
  // carries at least one.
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

std::expected<void, Error> SendFilm(cluster::Connection& connection,
                                    ProductFrame product,
                                    const device::PassRanges& ranges,
                                    const device::FilmBuffers& film) {
  FilmSender sender(product, ranges, film.counts, film.vars);
  while (true) {
    const auto sent = sender.SendNext(connection);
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
  const std::uint64_t views = wire.GetCount(kViewBytes);
  for (std::uint64_t index = 0; index < views && !wire.HasFailed(); ++index) {
    ProductView& view = committed.views.emplace_back();
    view.world_to_camera = GetMatrix(wire);
    view.world_to_ndc = GetMatrix(wire);
    view.file_pixel_aspect_ratio = wire.Get<float>();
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
  block.film_interval = std::chrono::duration<double>(wire.Get<double>());
  // A T of 0, below or not a number would have the render node send a film
  // after every batch, or never.
  if (block.passes.end < block.passes.first ||
      !(block.film_interval.count() > 0.0) ||
      !std::isfinite(block.film_interval.count())) {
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
  const auto has_figures = wire.Get<std::uint8_t>();
  if (has_figures > 1) {
    wire.Fail();
  } else if (has_figures == 1) {
    leave.figures = GetFigures(wire);
  }
  return Whole(wire, std::move(leave), MessageKind::kLeave);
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
