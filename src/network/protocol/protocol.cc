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
//    c. A zone is two numbers of 32 bits, its first image tile and its end.
//       Zone passes are an array of zones, each followed by its count of
//       passes. They go sorted and apart, as a ZonePasses holds them.
//    d. The figures of a frame go as src/network/protocol/figures_wire.cc
//       writes them. In a kBye they come last, as an optional.
// 2. Reading. Each reader takes the fields in the same order. It checks what
//    the type does not, such as an enum past its last value. A field that does
//    not read fails the reader, which then gives zeros. Whole looks at the end:
//    it refuses the message if the reader failed, or if bytes are left over.

#include "umbra/network/protocol/protocol.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "figures_wire.h"
#include "message_wire.h"
#include "umbra/base/core/error.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/crop.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/stage_identity/stage_identity.h"
#include "umbra/network/protocol/product_view.h"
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
using internal::GetKinds;
using internal::PutFigures;
using internal::PutKinds;
using internal::PutProduct;
using internal::PutZonePasses;
using internal::SendWritten;
using internal::Whole;
using internal::WireReader;
using internal::WireWriter;
using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::network::transport::MessageKind;

// The fewest bytes on the wire of each item that a list counts. GetCount
// checks a list's count against them.
// A device: its name's length, its kind and its memory, at least.
constexpr std::uint64_t kDeviceBytes = 8 + 1 + 8;
// A string: its length, at least.
constexpr std::uint64_t kStringBytes = 8;
// A time code: its flag, at least.
constexpr std::uint64_t kTimeCodeBytes = 1;
// A layer's digest: its identifier's length and its SHA-1's, at least.
constexpr std::uint64_t kLayerBytes = 2 * kStringBytes;
// A device's commit: its fit, its bytes held, and those of each kind.
constexpr std::uint64_t kCommitBytes =
    1 + 8 + (8 * contract::metric::kMemoryKinds);
// A product's view: two 4 × 4 matrices of doubles and a float.
constexpr std::uint64_t kViewBytes = (2 * 16 * 8) + 4;
// A count of passes.
constexpr std::uint64_t kCountBytes = 8;
// The fewest bytes of a device's live figures: 7 absent optionals.
constexpr std::uint64_t kLiveFiguresBytes = 7;

// An optional compile: a byte, then when the byte is 1 the compile's time and
// the names of its devices.
void PutCompile(WireWriter& out, const std::optional<NodeCompile>& compile) {
  out.Put<std::uint8_t>(compile.has_value() ? 1 : 0);
  if (!compile.has_value()) {
    return;
  }
  PutDuration(out, compile->time);
  out.Put<std::uint64_t>(compile->devices.size());
  for (const std::string& device : compile->devices) {
    out.PutString(device);
  }
}

// Reads an optional compile, as PutCompile writes one.
std::optional<NodeCompile> GetCompile(WireReader& wire) {
  const auto has = wire.Get<std::uint8_t>();
  if (has > 1) {
    wire.Fail();
  }
  if (has != 1) {
    return std::nullopt;
  }
  NodeCompile compile{.devices = {}, .time = GetDuration(wire)};
  const std::uint64_t devices = wire.GetCount(kStringBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    compile.devices.push_back(wire.GetString());
  }
  return compile;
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

// Writes an optional crop: a byte, 1 when there is one, then its width, its
// height and its two offsets.
void PutCrop(WireWriter& out,
             const std::optional<contract::product::Crop>& crop) {
  out.Put<std::uint8_t>(crop.has_value() ? 1 : 0);
  if (crop.has_value()) {
    for (const std::int32_t value : {
             crop->size.at(0),
             crop->size.at(1),
             crop->offset.at(0),
             crop->offset.at(1),
         }) {
      out.Put(value);
    }
  }
}

// Reads an optional crop, as PutCrop writes one. A byte above 1, or a width or
// a height below 1, fails the read.
std::optional<contract::product::Crop> GetCrop(WireReader& wire) {
  const auto has = wire.Get<std::uint8_t>();
  if (has == 0) {
    return std::nullopt;
  }
  contract::product::Crop crop;
  crop.size = {wire.Get<std::int32_t>(), wire.Get<std::int32_t>()};
  crop.offset = {wire.Get<std::int32_t>(), wire.Get<std::int32_t>()};
  if (has > 1 || crop.size.at(0) < 1 || crop.size.at(1) < 1) {
    wire.Fail();
    return std::nullopt;
  }
  return crop;
}

// The product frame PutProduct wrote.
ProductFrame GetProduct(WireReader& wire) {
  ProductFrame product;
  product.frame = wire.Get<base::quantity::FrameIndex>();
  product.product = wire.Get<base::quantity::ProductIndex>();
  return product;
}

// The bytes of a zone of zone passes: its first image tile, its end and its
// count of passes.
constexpr std::uint64_t kZoneBytes = 16;

// Reads zone passes as PutZonePasses wrote them: sorted, and apart, as a
// ZonePasses holds them. A zone that is empty, that holds no pass, that starts
// before the end of the zone before it, or that meets it with as many passes,
// fails the message. So the set reads back as it was written.
contract::film::ZonePasses GetZonePasses(WireReader& wire) {
  contract::film::ZonePasses passes;
  const std::uint64_t count = wire.GetCount(kZoneBytes);
  contract::film::ZoneCount last;
  for (std::uint64_t index = 0; index < count && !wire.HasFailed(); ++index) {
    const contract::film::ZoneCount held{
        .zone =
            {
                .first = wire.Get<base::quantity::ImageTileIndex>(),
                .end = wire.Get<base::quantity::ImageTileIndex>(),
            },
        .passes = wire.GetPasses(),
    };
    if (wire.HasFailed() || held.zone.IsEmpty() ||
        held.passes == base::quantity::PassCount() ||
        held.zone.first < last.zone.end ||
        (held.zone.first == last.zone.end && held.passes == last.passes)) {
      wire.Fail();
      break;
    }
    last = held;
    passes.Add(held.zone, held.passes);
  }
  return passes;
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

std::expected<void, Error> Send(transport::Connection& connection,
                                const RunMessage& run) {
  WireWriter out;
  out.PutString(run.scene);
  out.PutString(run.settings);
  out.Put(run.kind);
  out.Put(run.image_tile_order);
  out.Put<std::uint64_t>(run.time_codes.size());
  for (const std::optional<base::quantity::TimeCode>& time_code :
       run.time_codes) {
    PutTimeCode(out, time_code);
  }
  PutCrop(out, run.crop);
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
  for (const contract::stage_identity::LayerDigest& layer :
       ready.identity.layers) {
    out.PutString(layer.identifier);
    out.PutString(layer.sha1);
  }
  out.PutString(ready.identity.color_config.source);
  out.PutString(ready.identity.color_config.sha1);
  PutDuration(out, ready.load_time);
  PutOptionalDuration(out, ready.compile_time);
  out.Put(ready.origin);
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
  out.Put(frame.guiding);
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
    PutKinds(out, device.held_by_kind);
  }
  out.Put<std::uint64_t>(committed.views.size());
  for (const ProductView& view : committed.views) {
    PutTransform(out, view.world_to_camera);
    PutMatrix(out, view.world_to_ndc.Rows());
    out.Put(view.file_pixel_aspect_ratio);
  }
  PutKinds(out, committed.host_copies);
  return SendWritten(connection, MessageKind::kCommitted, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const ZoneRequest& request) {
  WireWriter out;
  out.Put(request.frame);
  return SendWritten(connection, MessageKind::kZoneRequest, out);
}

std::expected<void, Error> Send(transport::Connection& connection,
                                const HandedZone& taken) {
  WireWriter out;
  PutProduct(out, taken.product);
  out.Put(taken.zone.first);
  out.Put(taken.zone.end);
  out.Put(taken.passes.first);
  out.Put(taken.passes.end);
  PutDuration(out, taken.film_interval);
  return SendWritten(connection, MessageKind::kZone, out);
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
  PutZonePasses(out, lost.passes);
  out.Put<std::uint64_t>(lost.finished.Value());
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
  for (const base::quantity::ImageTilePassTotal finished : heartbeat.finished) {
    out.Put<std::uint64_t>(finished.Value());
  }
  out.Put<std::uint64_t>(heartbeat.devices.size());
  for (const base::machine::LiveFigures& device : heartbeat.devices) {
    PutLiveFigures(out, device);
  }
  PutOptionalDuration(out, heartbeat.sampled_disk);
  PutOptionalDuration(out, heartbeat.sampled_network);
  PutCompile(out, heartbeat.compiling);
  return SendWritten(connection, MessageKind::kHeartbeat, out);
}

std::expected<RunMessage, Error> ReadRun(std::span<const std::byte> payload) {
  WireReader wire(payload);
  RunMessage run;
  run.scene = wire.GetString();
  run.settings = wire.GetString();
  run.kind = wire.GetEnum(contract::metric::DeviceKind::kGpu);
  run.image_tile_order =
      wire.GetEnum(contract::product::ImageTileOrder::kSpiral);
  const std::uint64_t frames = wire.GetCount(kTimeCodeBytes);
  for (std::uint64_t index = 0; index < frames && !wire.HasFailed(); ++index) {
    run.time_codes.push_back(GetTimeCode(wire));
  }
  run.crop = GetCrop(wire);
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
    contract::stage_identity::LayerDigest& layer =
        ready.identity.layers.emplace_back();
    layer.identifier = wire.GetString();
    layer.sha1 = wire.GetString();
  }
  ready.identity.color_config.source = wire.GetString();
  ready.identity.color_config.sha1 = wire.GetString();
  ready.load_time = GetDuration(wire);
  ready.compile_time = GetOptionalDuration(wire);
  ready.origin = wire.GetEnum(NodeOrigin::kForked);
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
  frame.guiding = wire.GetEnum(FrameGuiding::kGuided);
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
    device.held_by_kind = GetKinds(wire);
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
  committed.host_copies = GetKinds(wire);
  return Whole(wire, std::move(committed), MessageKind::kCommitted);
}

std::expected<ZoneRequest, Error> ReadZoneRequest(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  ZoneRequest request;
  request.frame = wire.Get<base::quantity::FrameIndex>();
  return Whole(wire, request, MessageKind::kZoneRequest);
}

std::expected<HandedZone, Error> ReadHandedZone(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  HandedZone taken;
  taken.product = GetProduct(wire);
  taken.zone.first = wire.Get<base::quantity::ImageTileIndex>();
  taken.zone.end = wire.Get<base::quantity::ImageTileIndex>();
  taken.passes.first = wire.Get<base::quantity::PassIndex>();
  taken.passes.end = wire.Get<base::quantity::PassIndex>();
  taken.film_interval = GetDuration(wire);
  // T must be above 0. Otherwise the render node would send a film after
  // every batch.
  if (taken.zone.end < taken.zone.first ||
      taken.passes.end < taken.passes.first ||
      taken.film_interval <= std::chrono::nanoseconds::zero()) {
    wire.Fail();
  }
  return Whole(wire, taken, MessageKind::kZone);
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
  lost.passes = GetZonePasses(wire);
  lost.finished = base::quantity::ImageTilePassTotal(wire.Get<std::uint64_t>());
  if (lost.finished > contract::film::ImageTilePasses(lost.passes)) {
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
    heartbeat.finished.emplace_back(wire.Get<std::uint64_t>());
  }
  const std::uint64_t devices = wire.GetCount(kLiveFiguresBytes);
  for (std::uint64_t index = 0; index < devices && !wire.HasFailed(); ++index) {
    heartbeat.devices.push_back(GetLiveFigures(wire));
  }
  heartbeat.sampled_disk = GetOptionalDuration(wire);
  heartbeat.sampled_network = GetOptionalDuration(wire);
  heartbeat.compiling = GetCompile(wire);
  return Whole(wire, std::move(heartbeat), MessageKind::kHeartbeat);
}

std::expected<FilmHead, Error> ReadFilmHead(
    std::span<const std::byte> payload) {
  WireReader wire(payload);
  FilmHead head;
  head.product = GetProduct(wire);
  head.passes = GetZonePasses(wire);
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
