// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The protocol of a render: the messages that a coordinator node and a render
// node send each other, and their order. This file owns the protocol and the
// film grant.
//
// The problem. The coordinator node directs a render, and the render nodes do
// the rendering. They are separate processes, often on different machines, so
// one cannot call a function of the other or read its memory. All they have is
// one connection, which carries bytes both ways
// (include/umbra/network/transport/transport.h). So both ends must agree on
// what those bytes say, and on who speaks when.
//
// The solution. The two ends exchange messages. Each has a kind, such as
// kZone (include/umbra/network/transport/message.h), and most carry one
// struct of this file. The scene never crosses: each render node opens its
// files itself. Orders go one way, and finished parts of the image come back.
// The messages start once the handshake has opened the connection:
//
//   coordinator node                         render node
//
//   joining
//     kRun: scene, kind, frames       ────►  opens the scene
//                                     ◄────  kReady: its devices, the scene
//                                            files it read
//     kAccepted, or kRefused: why     ────►
//   each frame
//     kFrame: its products, the next  ────►  gives the frame to its devices
//                                     ◄────  kCommitted: which devices fit it
//                                     ◄────  kZoneRequest: more passes
//     kZone: passes to render, T     ────►  renders them
//                                     ◄────  kFilmReady: a film is due
//     kFilmSend: send that film       ────►
//                                     ◄────  kFilmHeader, kFilmChunk...
//     kFrame: the next frame          ────►
//                                     ◄────  kFigures: of the frame before
//   the end
//     kEnd                            ────►
//                                     ◄────  kFigures: of the last frame
//
// The exchange from kZoneRequest to kFilmChunk repeats until the frame is
// whole. The two overlap: a render node asks for passes while a film goes out.
//
// A guided frame (FrameGuiding) starts with a learning phase, after the
// commits: the coordinator node and its own render node exchange kLearn,
// kSamples and kField (include/umbra/network/protocol/learning_messages.h).
// The coordinator node answers no kZoneRequest of the frame before it has
// sent every render node the frame's field.
//
// Four kinds may come at other moments:
//
// - kHeartbeat, from both ends, every second. It says that the sender is alive
//   (include/umbra/network/protocol/liveness.h).
// - kPassesLost, from a render node. One of its GPUs failed and lost passes,
//   which the coordinator node hands out again.
// - kStop, from the coordinator node. It asks the render node to leave.
// - kBye, from a render node. It leaves, and says why (LeaveCause). A render
//   node that was asked to leave first sends the films of what it rendered.
//
// Zones. A product frame is one image file, or render product, of one frame.
// Its work is cut into zones: runs of the image's image tiles, each with the
// passes left of them (include/umbra/contract/pass/zone_feed.h). A partial
// film and the passes that a device lost count their passes in each zone
// (include/umbra/contract/film/zone_passes.h). An empty zone says that every
// pass of the product frame is in the image, so nothing is left to render. Each
// zone also brings T, the film interval: about how often the render node sends
// a film (include/umbra/coordinator/run/film_interval.h). The T of the last
// zone received counts, and kFirstFilmInterval before the first.
//
// Chunks. A partial film holds what a render node rendered of a product frame
// since its last one (include/umbra/contract/pass/product_passes.h). It is
// large. Take 1920 × 1080 pixels with a color and a depth: with the count of
// samples, that is 6 numbers of 4 bytes per pixel, or 50 MB. A link of
// 1 Gbit/s needs 0.4 s for it. As one message, it would hold up every message
// behind it. So it crosses as a header, then chunks of at most 256 KiB, here
// 190 of 2 ms each. Other messages slip in between:
//
//   header │ chunk 1 │ chunk 2 │ kZoneRequest │ chunk 3 │ ...
//
// The chunks carry the planes of the film, float32 numbers in the order of
// include/umbra/contract/film/film_layout.h: the counts, then each var. Each
// chunk ends at the end of a pixel, because some planes fold all the numbers
// of a pixel together.
//
// The film grant. The coordinator node folds one film of a product at a time
// (include/umbra/contract/film/product_film.h). If two render nodes sent theirs
// at once, it would have to keep one of them whole in its memory. So a render
// node first says that it has a film (kFilmReady), and sends it only once the
// coordinator node grants it (kFilmSend). Its devices render on meanwhile.
//
// src/network/protocol/wire.h says how a message becomes bytes.
// include/umbra/network/protocol/film_sender.h sends a film's header and
// chunks.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// The most bytes of planes that a kFilmChunk carries, well below the largest
// message, 1 MiB. It equals kUnsentLimit, so a heartbeat waits for a chunk or
// two (include/umbra/network/transport/tcp_transport.h). A chunk carries fewer
// bytes when the next whole pixel does not fit. A larger pixel goes alone.
inline constexpr std::uint64_t kFilmChunkBytes =
    (256U * base::quantity::kKiB).Value();

// T before a render node's first zone. It is the shortest T that the
// coordinator node chooses (include/umbra/coordinator/run/film_interval.h), so
// that the first film comes soon. The coordinator node measures that film to
// choose the next T.
inline constexpr std::chrono::nanoseconds kFirstFilmInterval =
    std::chrono::seconds(1);

// One render product at one frame, as the wire names it.
struct ProductFrame {
  // The frame's number in the run, from 0, in the order of kRun's time codes.
  base::quantity::FrameIndex frame;
  // The product's index in the RenderSettings' order.
  base::quantity::ProductIndex product;

  friend bool operator==(const ProductFrame&, const ProductFrame&) = default;
};

// kRun: what the render node renders.
struct RunMessage {
  // The scene's file, as an absolute path. Every render node opens it from
  // the same file system.
  std::string scene;
  // The path of the RenderSettings prim the render uses.
  std::string settings;
  // The kind of device that the run renders on. A render node of the other kind
  // leaves (LeaveCause::kOtherKind).
  contract::metric::DeviceKind kind = contract::metric::DeviceKind::kCpu;
  // The image tile order that the settings choose (see ImageTileOrder).
  contract::product::ImageTileOrder image_tile_order =
      contract::product::ImageTileOrder::kHilbert;
  // The time code of each frame of the run, in order: the moment of the scene
  // that the frame shows. None stands for the default time.
  std::vector<std::optional<base::quantity::TimeCode>> time_codes;
  // The frame in progress, which a render node that joins starts from.
  base::quantity::FrameIndex current_frame;
};

// A device of a render node, as the render node reports it in kReady.
struct NodeDevice {
  // The device's name on the render node ("cpu0", "gpu1").
  std::string name;
  // What the device is.
  contract::metric::DeviceKind kind = contract::metric::DeviceKind::kCpu;
  // The device's memory; 0 when unknown.
  base::quantity::Bytes memory_bytes{0};
};

// `figures` with the name of `device`, and with its memory named for its kind:
// RAM for a CPU, VRAM for a GPU. The board of live figures holds them so
// (include/umbra/base/machine/live_devices.h).
[[nodiscard]] base::machine::NamedFigures NamedFiguresOf(
    const NodeDevice& device, const base::machine::LiveFigures& figures);

// The same for each device: the first of `figures` goes with the first of
// `devices`, and so on. Whatever is left over in the longer list is dropped.
[[nodiscard]] std::vector<base::machine::NamedFigures> NamedFiguresOf(
    std::span<const NodeDevice> devices,
    std::span<const base::machine::LiveFigures> figures);

// How a render node came to the run.
enum class NodeOrigin : std::uint8_t {
  // It joined from a cluster (`umbra join`), or from a test.
  kJoined,
  // The coordinator node's own command started it on its machine (`umbra
  // render`). It traces the learning phase of each guided frame
  // (include/umbra/contract/pass/learning.h).
  kForked,
};

// kReady: the render node has opened the stage, and is ready to render. Its
// hello has already named its host.
struct NodeReady {
  // The devices the render node renders on, in its order.
  std::vector<NodeDevice> devices;
  // The digests of the files the render node read for the stage, which must
  // equal the coordinator node's
  // (include/umbra/contract/provenance/stage_identity.h).
  contract::provenance::StageIdentity identity;
  // How long the render node took to open the stage.
  std::chrono::nanoseconds load_time{};
  // How long its devices compiled their programs, after the stage opened, or
  // none when none did (include/umbra/device/pipeline/device.h).
  std::optional<std::chrono::nanoseconds> compile_time;
  // How the render node came to the run.
  NodeOrigin origin = NodeOrigin::kJoined;
};

// kRefused: why the coordinator node refuses a render node.
struct Refusal {
  // The reason, for the render node's warning.
  std::string reason;
};

// Whether a frame's products render guided by a field that a learning phase
// trains (include/umbra/contract/pass/learning.h). The messages of the
// learning phase are in include/umbra/network/protocol/learning_messages.h.
enum class FrameGuiding : std::uint8_t {
  // The devices render at once, with no field.
  kUnguided,
  // The devices wait for the frame's field (kField, FieldUse::kRendering)
  // before they render any product.
  kGuided,
};

// kFrame: the frame every render node renders next.
struct FrameAnnouncement {
  // The frame's number in the run.
  base::quantity::FrameIndex frame;
  // The frame's time code; none for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The prim paths of the frame's products, in the RenderSettings' order.
  std::vector<std::string> products;
  // The next frame to be announced, which the render node syncs ahead. A run
  // that resumes skips the finished frames. None after the last to render.
  std::optional<base::quantity::FrameIndex> next = std::nullopt;
  // Whether the frame's products wait for a guiding field.
  FrameGuiding guiding = FrameGuiding::kUnguided;
};

// Whether a frame's render data fit a device's memory.
enum class DeviceFit : std::uint8_t {
  // The data fit, and the device renders the frame.
  kFits,
  // The data did not fit. The device sits the frame out and renders none
  // of its passes. Sitting out is no error.
  kSatOut,
};

// One device's commit of a frame, as kCommitted reports it.
struct DeviceCommit {
  // See DeviceFit.
  DeviceFit fit = DeviceFit::kFits;
  // The bytes the device holds after the commit; 0 when unknown.
  base::quantity::Bytes held_bytes{0};
};

// How a product's camera saw the frame. The product's file records it, so that
// a program that edits the image later finds where a point of the scene lies in
// it (include/umbra/coordinator/image/product_file.h). The coordinator node
// writes that file, but holds no scene and no camera. So a render node gives it
// the view that its sync evaluated.
struct ProductView {
  // From the scene's world space to the camera's space
  // (include/umbra/base/math/spaces.h). The file's worldToCamera.
  base::math::Transformd<base::math::World, base::math::Camera> world_to_camera;
  // From world space to a position in the image, in NDC, for row vectors
  // (CameraToNdc, include/umbra/render/backend/camera/camera_rays.h).
  base::math::Projectiond<base::math::World> world_to_ndc;
  // The pixel aspect ratio of the file, with the camera's aperture
  // conformed to the image.
  float file_pixel_aspect_ratio = 1.0F;
};

// kCommitted: the render node's devices have committed the frame.
struct CommittedFrame {
  // The frame's number.
  base::quantity::FrameIndex frame;
  // Each device's commit, in the order kReady gave the devices.
  std::vector<DeviceCommit> devices;
  // Each product's view of the frame, in the RenderSettings' order. Empty
  // for a render node whose stage gives none.
  std::vector<ProductView> views;
};

// kZoneRequest: the render node asks for passes of the current frame.
struct ZoneRequest {
  // The frame the render node renders. The coordinator node ignores a request
  // for a frame that is over.
  base::quantity::FrameIndex frame;
};

// kZone: passes of a product frame for a render node to render. An empty
// zone says that every pass of the product frame is folded.
struct HandedZone {
  // The product frame.
  ProductFrame product;
  // The image tiles of the zone
  // (include/umbra/contract/product/image_tiles.h); empty for none left.
  contract::product::Zone zone{};
  // The zone's passes, [first, end); empty for none left.
  contract::film::PassBatch passes{};
  // T, the render node's film interval, above 0. From now on, the render node
  // sends a partial film of each product frame about every T. T is in whole
  // nanoseconds, as on the wire, so a zone that is read and sent again
  // crosses as the same bytes.
  std::chrono::nanoseconds film_interval{kFirstFilmInterval};
};

// kFilmReady: the render node has a partial film of a product frame to send.
struct FilmReady {
  // The product frame.
  ProductFrame product;
};

// kFilmSend: the coordinator node grants the render node's partial film of a
// product frame, which the render node then sends.
struct FilmGrant {
  // The product frame.
  ProductFrame product;
};

// A render node's compile of its GPU programs, as its heartbeats tell it.
struct NodeCompile {
  // The devices that compile, by name, such as "gpu0".
  std::vector<std::string> devices;
  // How long they have compiled so far.
  std::chrono::nanoseconds time{};
};

// kHeartbeat from a render node. The coordinator node's own heartbeat carries
// nothing. A render node's also brings what the coordinator node shows while
// the frame renders: the passes finished, which move the progress between two
// films (include/umbra/coordinator/run/product_progress.h), how each device is
// doing, and how long the render node waited for files.
//
// Until the render node is ready (kReady), it holds the two waits, with frame
// 0, no pass and no device, and the compile of its GPU programs while it lasts.
struct NodeHeartbeat {
  // The frame of the render node's feeds.
  base::quantity::FrameIndex frame;
  // For each product of the frame, by its index, the passes the devices
  // have finished so far, sent in a film or not, as passes of image tiles:
  // a pass of a zone of 64 image tiles counts 64. Each count only grows.
  std::vector<base::quantity::ImageTilePassTotal> finished;
  // Each device's live figures, in the order of the render node's devices
  // (kReady), as the live progress shows them
  // (include/umbra/base/machine/live_devices.h). Each figure may be absent. The
  // GPUs' shares make the machine's GPU line: `umbra join` shows its own, and
  // `umbra render` those of the render node it forks.
  std::vector<base::machine::LiveFigures> devices;
  // The time the render node's wait sampler caught its threads waiting on
  // the disk: on a virtiofs mount (include/umbra/base/machine/wait_sampler.h).
  // It counts from the sampler's start in the render node's process, so a
  // heartbeat that is lost loses no time. Absent if the sampler has no source.
  std::optional<std::chrono::nanoseconds> sampled_disk;
  // The same time, caught waiting on a FUSE network mount.
  std::optional<std::chrono::nanoseconds> sampled_network;
  // The compile of its GPU programs, before kReady, while it lasts; absent at
  // any other time. The coordinator node shows it as a line of its own.
  std::optional<NodeCompile> compiling;
};

// kFilmHeader: the head of a partial film.
struct FilmHead {
  // The product frame.
  ProductFrame product;
  // The passes the film holds, in each zone
  // (include/umbra/contract/film/zone_passes.h).
  contract::film::ZonePasses passes;
  // How many floats the count plane and the vars' planes hold together. The
  // chunks that follow carry them, so the last chunk is the one that reaches
  // this number.
  contract::film::FilmFloatCount floats;
};

// kFilmChunk: the next bytes of a partial film's planes.
struct FilmChunk {
  // The product frame.
  ProductFrame product;
  // The bytes, viewed in the received message. They are valid until the
  // connection's next Receive.
  std::span<const std::byte> bytes;
};

// kPassesLost: passes that a failed GPU lost, for the coordinator node to hand
// out again.
struct PassesLost {
  // The product frame.
  ProductFrame product;
  // The passes lost, in each zone.
  contract::film::ZonePasses passes;
  // How many of the lost passes the device had finished, as passes of image
  // tiles. The heartbeats counted them, so the coordinator node takes them off
  // the progress.
  base::quantity::ImageTilePassTotal finished;
};

// Why a render node leaves its run.
enum class LeaveCause : std::uint8_t {
  // It was asked to: by the coordinator node (kStop), or by a request to its
  // own process to stop.
  kAsked,
  // It has a problem, and cannot go on. It cannot open the stage, its products
  // differ from those announced, or it failed to sync, commit or render a
  // frame.
  kProblem,
  // The run is for the other kind of device.
  kOtherKind,
};

// kBye: the render node leaves the run.
struct NodeBye {
  // What makes the render node leave. The coordinator node warns of every
  // kProblem, and logs the others at info. A kOtherKind after the render node
  // was accepted is a problem too.
  LeaveCause cause = LeaveCause::kProblem;
  // Why the render node leaves, in words, for the coordinator node's log.
  std::string reason;
  // The error that made the render node leave, as a failed device gave it.
  // Empty for none.
  std::string message;
  // The figures of the frame the render node leaves, when it leaves
  // cleanly with its films sent. None otherwise.
  std::optional<RenderNodeFigures> figures;
};

// Each sends its struct on `connection`, as the message of the struct's kind.
// Fails as Connection::Send does.
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const RunMessage& run);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const NodeReady& ready);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const Refusal& refusal);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const FrameAnnouncement& frame);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const CommittedFrame& committed);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const ZoneRequest& request);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const HandedZone& taken);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const FilmReady& ready);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const FilmGrant& grant);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const PassesLost& lost);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const NodeBye& bye);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const NodeHeartbeat& heartbeat);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const RenderNodeFigures& figures);

// Each reads the payload of a message of its kind. Fails with kInvalidArgument
// when the payload does not read as that kind, or has bytes left over.
[[nodiscard]] std::expected<RunMessage, base::core::Error> ReadRun(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<NodeReady, base::core::Error> ReadReady(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<Refusal, base::core::Error> ReadRefusal(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FrameAnnouncement, base::core::Error> ReadFrame(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<CommittedFrame, base::core::Error> ReadCommitted(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<ZoneRequest, base::core::Error> ReadZoneRequest(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<HandedZone, base::core::Error> ReadHandedZone(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FilmReady, base::core::Error> ReadFilmReady(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FilmGrant, base::core::Error> ReadFilmGrant(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<PassesLost, base::core::Error> ReadPassesLost(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<NodeBye, base::core::Error> ReadBye(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<NodeHeartbeat, base::core::Error> ReadHeartbeat(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<RenderNodeFigures, base::core::Error> ReadFigures(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FilmHead, base::core::Error> ReadFilmHead(
    std::span<const std::byte> payload);
// The chunk views `payload`, which must outlive the chunk.
[[nodiscard]] std::expected<FilmChunk, base::core::Error> ReadFilmChunk(
    std::span<const std::byte> payload UMBRA_LIFETIMEBOUND);

}  // namespace umbra::network::protocol

UMBRA_ASSUME_NONNULL_END
