// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The messages that a coordinator node and a render node exchange over the
// render node's one connection, and how each is laid out. The messages
// start once the greetings are done
// (include/umbra/network/transport/transport.h). No scene crosses the
// connection, since every render node opens the stage itself. Only the run, the
// frames, the blocks of passes and the partial films cross.
//
//   coordinator node                             render node
//   kRun: scene, settings, frames,       ──────►  opens the stage
//         the current frame
//                                        ◄──────  kReady: devices, the
//                                                 stage's identity, load
//                                                 (or kBye: why it cannot
//                                                 open the stage)
//   kAccepted, or kRefused: why          ──────►
//   kFrame: number, time code, products  ──────►  commits the frame it
//                                                 synced while the one
//                                                 before rendered
//                                        ◄──────  kCommitted: each device
//                                                 fit or sat out
//                                        ◄──────  kBlockRequest: the frame
//   kBlock: product frame, passes, T     ──────►  its feed takes them;
//          ...                                    its films follow T
//                                        ◄──────  kFilmReady: a film is due
//   kFilmSend, once the product film
//   is free to fold it                   ──────►
//                                        ◄──────  kFilmHeader, kFilmChunk...
//                                        ◄──────  kPassesLost, of a failed GPU
//                                        ◄──────  kHeartbeat, every second:
//                                                 the passes finished, and
//                                                 each device's live figures
//   kHeartbeat, every second             ──────►
//   kFrame: the next frame               ──────►
//                                        ◄──────  kFigures: the frame
//                                                 before's figures
//   kStop: leave cleanly                 ──────►  sends its films, then
//                                        ◄──────  kBye: why, and the
//                                                 error, when it cannot
//                                                 go on or is asked to
//                                                 stop; its figures, when
//                                                 it leaves cleanly
//   kEnd, after the last frame           ──────►
//                                        ◄──────  kFigures: the last
//                                                 frame's
//
// Product frames. A product frame is one render product at one frame. The
// wire names it by two numbers: the frame's number in the run, and the
// product's index in the RenderSettings' order.
//
// Blocks. A block is a range of a product frame's passes
// (include/umbra/contract/pass/blocks.h). An empty block says that the product
// frame has no pass left at all: every pass is folded. The empty block ends
// the render node's feed of the product frame.
//
// The film interval. Each block carries T, the render node's film interval.
// The coordinator node chooses T, and may change it from one block to the next
// (include/umbra/coordinator/run/film_interval.h). The render node schedules
// its partial films by the T of the last block it received. Before its first
// block, T is kFirstFilmInterval. A block holds T in whole nanoseconds, as
// the wire carries it. So a block read from the wire is sent again as the
// same bytes.
//
// Partial films. A partial film merges the render node's device films of a
// product frame. It holds each pixel's count of samples, and the running
// mean of each var over the passes of its ranges
// (include/umbra/contract/film/film_layout.h). It crosses in this order:
//
// 1. its header;
// 2. its count plane, then its vars' planes, as raw float32 in the film's
//    layout. The planes go in chunks of at most kFilmChunkBytes.
//
// The chunks keep any message on the connection from waiting behind a whole
// film. Each chunk ends on a pixel of the plane it ends in. So no chunk
// splits a pixel whose floats fold together, as in a plane of ranked
// entries.
//
// The grant. A render node sends a film only once the coordinator node grants
// it: kFilmReady, then kFilmSend. The coordinator node grants one film at a
// time per product frame. So no film waits whole in memory on either side
// (include/umbra/contract/film/product_film.h).
//
// Every number is little-endian, as src/network/protocol/wire.h writes it. So a
// coordinator node and a render node may be of different architectures. A
// payload that does not read as its kind's fails with kInvalidArgument.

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
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::protocol {

// The most bytes of planes that a kFilmChunk carries. The size is small
// against the connection's largest message. It is also small against the
// time a heartbeat may wait for the chunk to leave. A chunk carries fewer
// bytes when the next whole pixel does not fit. A chunk carries one pixel
// when even that one pixel does not fit.
inline constexpr std::uint64_t kFilmChunkBytes =
    (256U * base::quantity::kKiB).Value();

// T before a render node's first block. It is the shortest T the
// coordinator node chooses (include/umbra/coordinator/run/film_interval.h). So
// the render node's first film comes soon. The coordinator node's choice of T
// waits on that film.
inline constexpr std::chrono::nanoseconds kFirstFilmInterval =
    std::chrono::seconds(1);

// One render product at one frame, as the wire names it.
struct ProductFrame {
  // The frame's number in the run, from 0, in the order of kRun's time
  // codes.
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
  // The time code of each frame of the run, in order. None stands for the
  // default time.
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

// `figures` as the board holds them for `device`
// (include/umbra/base/machine/live_devices.h): by the device's name, with its
// memory named for its kind.
[[nodiscard]] base::machine::NamedFigures NamedFiguresOf(
    const NodeDevice& device, const base::machine::LiveFigures& figures);

// `figures` of `devices`, in order, as the board holds them. Extra figures
// or devices are left out.
[[nodiscard]] std::vector<base::machine::NamedFigures> NamedFiguresOf(
    std::span<const NodeDevice> devices,
    std::span<const base::machine::LiveFigures> figures);

// kReady: the render node, once it has opened the stage. Its hello named
// its host (include/umbra/network/transport/transport.h).
struct NodeReady {
  // The devices the render node renders on, in its order.
  std::vector<NodeDevice> devices;
  // The identity of the stage the render node opened. The coordinator node
  // compares it with its own.
  contract::provenance::StageIdentity identity;
  // How long the render node took to open the stage.
  std::chrono::nanoseconds load_time{};
};

// kRefused: why the coordinator node refuses a render node.
struct Refusal {
  // The reason, for the render node's warning.
  std::string reason;
};

// kFrame: the frame every render node renders next.
struct FrameAnnouncement {
  // The frame's number in the run.
  base::quantity::FrameIndex frame;
  // The frame's time code; none for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The prim paths of the frame's products, in the RenderSettings' order.
  std::vector<std::string> products;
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

// How a product's camera saw the frame, as the render node's sync
// evaluated it. The product's file records this view. With it, a compositor
// finds where a world point lands in the image
// (include/umbra/coordinator/image/product_file.h). The coordinator node has no
// camera model and holds no scene. So it writes the view as a render node gives
// it.
struct ProductView {
  // What the file records as its worldToCamera.
  base::math::Transformd<base::math::World, base::math::Camera> world_to_camera;
  // The projection from world space to the image's NDC, for row vectors
  // (render::backend::camera::CameraToNdc).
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

// kBlockRequest: the render node asks for passes of the current frame.
struct PassRequest {
  // The frame the render node renders, which the request confirms.
  base::quantity::FrameIndex frame;
};

// kBlock: passes of a product frame handed to a render node. An empty
// block says that none are left, and every pass is folded.
struct PassBlock {
  // The product frame.
  ProductFrame product;
  // The block's passes, [first, end); empty for none left.
  contract::film::PassBatch passes{};
  // T, the render node's film interval, above 0. The coordinator node chose it
  // when it sized the block. From now on, the render node sends a partial
  // film of each product frame every T.
  std::chrono::nanoseconds film_interval{kFirstFilmInterval};
};

// kFilmReady: the render node has a partial film of a product frame to
// send.
struct FilmReady {
  // The product frame.
  ProductFrame product;
};

// kFilmSend: the coordinator node grants the render node's partial film of a
// product frame. The render node then sends it.
struct FilmGrant {
  // The product frame.
  ProductFrame product;
};

// kHeartbeat from a render node. It says that the render node is there, how
// far its devices are with the current frame, and what each device says of
// itself. The coordinator node's
// progress counts these passes between two films
// (include/umbra/coordinator/run/product_progress.h). It also says how long
// the render node's threads waited on FUSE mounts. The coordinator node's
// own heartbeat carries nothing.
//
// A render node beats from the run on (kRun). Until it is ready (kReady),
// its heartbeat holds the sampled waits alone: the frame 0, no pass and no
// device.
struct NodeHeartbeat {
  // The frame of the render node's feeds.
  base::quantity::FrameIndex frame;
  // For each product of the frame, by its index, the passes the devices
  // have finished so far, sent in a film or not. Each count only grows.
  std::vector<base::quantity::PassCount> finished;
  // Each device's live figures, in the order of the render node's devices
  // (kReady), as the live progress shows them
  // (include/umbra/base/machine/live_devices.h). Each figure may be absent. On
  // the wire, a device is 7 optionals: the time waited in nanoseconds, the
  // memory in use and in all in bytes, the slowdown as a byte, and a GPU's
  // shares of the last second busy, throttled and taken by other processes,
  // as doubles. The GPUs' shares make the machine's GPU line: `umbra join`
  // shows its own, and `umbra render` those of the render node it forks.
  std::vector<base::machine::LiveFigures> devices;
  // The time the render node's wait sampler caught its threads waiting on
  // the disk: on a virtiofs mount (include/umbra/base/machine/wait_sampler.h).
  // It is cumulative, from the sampler's start in the render node's process,
  // and absent when the sampler has no source. On the wire, it is an
  // optional duration in nanoseconds.
  std::optional<std::chrono::nanoseconds> sampled_disk;
  // The same time, caught waiting on the network mounts: on a FUSE network
  // mount.
  std::optional<std::chrono::nanoseconds> sampled_network;
};

// kFilmHeader: the head of a partial film.
struct FilmHead {
  // The product frame.
  ProductFrame product;
  // The passes the film's means average, as ranges. They cross sorted and
  // apart.
  contract::film::PassRanges ranges;
  // The floats of the count plane and the vars' planes. The film's chunks
  // carry them.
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

// kPassesLost: what a failed GPU lost, for the coordinator to hand out again.
struct PassesLost {
  // The product frame.
  ProductFrame product;
  // The passes lost.
  contract::film::PassRanges ranges;
  // The passes of `ranges` finished, which the heartbeats counted.
  base::quantity::PassCount finished;
};

// kBye: the render node leaves the run.
struct NodeBye {
  // Why the render node leaves, for the coordinator node's warning.
  std::string reason;
  // The error that made the render node leave, as a failed device gave it.
  // Empty for none.
  std::string message;
  // The figures of the frame the render node leaves, when it leaves
  // cleanly with its films sent. None otherwise.
  std::optional<RenderNodeFigures> figures;
};

// Sends the message on `connection`. Fails as Connection::Send does.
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
    transport::Connection& connection, const PassRequest& request);
[[nodiscard]] std::expected<void, base::core::Error> Send(
    transport::Connection& connection, const PassBlock& block);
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

// A partial film going out, one message at a time. A sender may then send
// other messages between two of the film's messages. The film goes out in
// this order:
//
// 1. its header;
// 2. its planes, viewed in place: the count plane, then the vars' planes in
//    the layout's order. They go in chunks of at most kFilmChunkBytes, and
//    each chunk ends on a pixel.
//
// The planes must outlive the FilmSender.
class FilmSender {
 public:
  // The film of `product`, of the passes of `ranges`, whose count plane is
  // `counts` and whose vars' planes are `vars` (contract::film::FilmBuffers).
  FilmSender(ProductFrame product, contract::film::PassRanges ranges,
             std::span<const float> counts UMBRA_LIFETIME_CAPTURE_BY_THIS,
             std::span<const contract::product::FilmVar> vars
                 UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Sends the film's next message on `connection`. Returns true once that
  // message was the last. Fails as Connection::Send does. The messages sent
  // before the failure are lost with the connection.
  [[nodiscard]] std::expected<bool, base::core::Error> SendNext(
      transport::Connection& connection);

 private:
  // Sends the header, or the next chunk, on `connection`.
  [[nodiscard]] std::expected<void, base::core::Error> SendHeader(
      transport::Connection& connection) const;
  [[nodiscard]] std::expected<void, base::core::Error> SendChunk(
      transport::Connection& connection);
  // Moves next_ past the planes sent whole.
  void SkipSent();

  // One plane going out.
  struct PlaneBytes {
    // The plane's bytes not yet sent: whole pixels.
    std::span<const std::byte> rest;
    // The bytes of one pixel of the plane, 4 per channel. No chunk ends
    // within a pixel.
    std::size_t pixel = sizeof(float);
  };

  ProductFrame product_;
  contract::film::PassRanges ranges_;
  // Each plane, in order. next_ is the first plane with bytes not yet sent.
  std::vector<PlaneBytes> rest_;
  std::size_t next_ = 0;
  // What goes out next.
  enum class Part : std::uint8_t { kHeader, kChunk };
  Part part_ = Part::kHeader;
};

// Reads the payload of a message of its kind.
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
[[nodiscard]] std::expected<PassRequest, base::core::Error> ReadPassRequest(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<PassBlock, base::core::Error> ReadBlock(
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
