// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The messages a coordinator and a render node exchange over the one
// connection of a render node, once its greetings are done
// (include/umbra/cluster/transport.h), and how each is laid out: no scene
// crosses it, since every render node opens the stage itself; only the
// run, the frames, the blocks of passes and the partial films do.
//
//   coordinator                                  render node
//   kRun: scene, settings, frames,       ──────►  opens the stage
//         the current frame
//                                        ◄──────  kJoin: host, devices,
//                                                 the stage's identity, load
//                                                 (or kLeave: why it cannot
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
//   kFilmSend, once the product's film
//   is free to fold it                   ──────►
//                                        ◄──────  kFilmHeader, kFilmChunk...
//                                        ◄──────  kHeartbeat, every second:
//                                                 the passes finished
//   kHeartbeat, every second             ──────►
//   kFrame: the next frame               ──────►
//                                        ◄──────  kFigures: the frame
//                                                 before's figures
//   kStop: leave cleanly                 ──────►  sends its films, then
//                                        ◄──────  kLeave: why, and the
//                                                 error, when it cannot
//                                                 go on or is asked to
//                                                 stop; its figures, when
//                                                 it leaves cleanly
//   kEnd, after the last frame           ──────►
//                                        ◄──────  kFigures: the last
//                                                 frame's
//
// A product frame, one render product at one frame, is named on the wire
// by the frame's number in the run and the product's index in the
// RenderSettings' order. A block is a range of its passes (see
// include/umbra/remote/blocks.h), and an empty block of a product frame
// says that it has no pass left at all, every pass of it folded, which
// ends the render node's feed of it. Each block carries T, the render
// node's film interval, which the coordinator chooses and may change from
// one block to the next (include/umbra/coordinator/film_interval.h): the
// render node schedules its partial films by the T of the last block it
// received, kFirstFilmInterval before its first. A partial film is the merge of
// the render node's devices' films of a product frame, each pixel's count of
// samples and the running mean of each var over the passes of its ranges
// (include/umbra/device/film.h): its header first, then its count plane and
// its vars' planes, raw float32 as the film lays them out, in chunks of at
// most kFilmChunkBytes, so that no message on the connection waits behind a
// whole film. Each chunk ends on a pixel of the plane it ends in, so that no
// chunk splits a pixel whose floats fold together, as a plane of ranked
// entries does. A render node sends a film only once the coordinator has let it
// (kFilmReady, then kFilmSend), one at a time per product frame, so that no
// film waits whole in memory on either side
// (include/umbra/coordinator/film_fold.h).
//
// Every number is little-endian, as src/remote/wire.h writes it, so that a
// coordinator and a render node may be of different architectures. A
// payload that does not read as its kind's fails with kInvalidArgument.

#ifndef UMBRA_REMOTE_PROTOCOL_H_
#define UMBRA_REMOTE_PROTOCOL_H_

#include <Imath/ImathMatrix.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// The most bytes of planes a kFilmChunk carries: small against the
// connection's largest message, and against the time a heartbeat may wait
// for it to leave. A chunk carries fewer when a whole pixel no longer fits,
// and one pixel when even that one does not.
inline constexpr std::uint64_t kFilmChunkBytes = std::uint64_t{1} << 18U;

// T before a render node's first block: the shortest the coordinator
// chooses (include/umbra/coordinator/film_interval.h), so that its first
// film, which the coordinator's choice waits on, comes soon.
inline constexpr std::chrono::duration<double> kFirstFilmInterval{1.0};

// One render product at one frame, as the wire names it.
struct ProductFrame {
  // The frame's number in the run, from 0, in the order of kRun's time
  // codes.
  std::uint32_t frame = 0;
  // The product's index in the RenderSettings' order.
  std::uint32_t product = 0;

  friend bool operator==(const ProductFrame&, const ProductFrame&) = default;
};

// kRun: what the render node renders.
struct RunMessage {
  // The scene's file, as an absolute path, which every render node opens
  // from the same file system.
  std::string scene;
  // The path of the RenderSettings prim the render uses.
  std::string settings;
  // The time code of each frame of the run, in order; none for the
  // default time.
  std::vector<std::optional<double>> time_codes;
  // The frame in progress, which a render node that joins starts from.
  std::uint32_t current_frame = 0;
};

// A device of a render node, as it reports it in kJoin.
struct NodeDevice {
  // Its name on the render node ("cpu0", "gpu1").
  std::string name;
  // What it is.
  device::DeviceKind kind = device::DeviceKind::kCpu;
  // Its memory, in bytes; 0 when unknown.
  std::uint64_t memory_bytes = 0;
};

// kJoin: the render node, once it has opened the stage.
struct NodeJoin {
  // Its machine's host name.
  std::string host;
  // The devices it renders on, in its order.
  std::vector<NodeDevice> devices;
  // The identity of the stage it opened, which the coordinator compares
  // with its own.
  render::StageIdentity identity;
  // How long opening the stage took it.
  std::chrono::nanoseconds load_time{};
};

// kRefused: why the coordinator refuses a render node.
struct Refusal {
  // The reason, for its warning.
  std::string reason;
};

// kFrame: the frame every render node renders next.
struct FrameAnnouncement {
  // Its number in the run.
  std::uint32_t frame = 0;
  // Its time code; none for the default time.
  std::optional<double> time_code;
  // The prim paths of its products, in the RenderSettings' order.
  std::vector<std::string> products;
};

// Whether a frame's render data fit a device's memory.
enum class DeviceFit : std::uint8_t {
  // It fit: the device renders the frame.
  kFits,
  // It did not: the device sits the frame out, rendering none of its
  // passes, which is no error.
  kSatOut,
};

// One device's commit of a frame, as kCommitted reports it.
struct DeviceCommit {
  // See DeviceFit.
  DeviceFit fit = DeviceFit::kFits;
  // The bytes it holds after the commit; 0 when unknown.
  std::uint64_t held_bytes = 0;
};

// How a product's camera saw the frame, as the render node's sync
// evaluated it: what the product's file records of it, so that a
// compositor can find where a world point lands in the image
// (include/umbra/render/product_file.h). The coordinator has no camera
// model and holds no scene, so it writes these as a render node gives them.
struct ProductView {
  // From world space to the camera's, for row vectors.
  Imath::M44d world_to_camera;
  // From world space to the image's NDC, for row vectors
  // (device::CameraToNdc).
  Imath::M44d world_to_ndc;
  // The pixel aspect ratio of the file, the camera's aperture conformed
  // to the image.
  float file_pixel_aspect_ratio = 1.0F;
};

// kCommitted: the render node's devices have committed the frame.
struct CommittedFrame {
  // The frame's number.
  std::uint32_t frame = 0;
  // Each device's commit, in the order kJoin gave the devices.
  std::vector<DeviceCommit> devices;
  // Each product's view of the frame, in the RenderSettings' order; empty
  // for a render node whose stage gives none.
  std::vector<ProductView> views;
};

// kBlockRequest: the render node asks for passes of the current frame.
struct PassRequest {
  // The frame it renders, which the request confirms.
  std::uint32_t frame = 0;
};

// kBlock: passes of a product frame handed to a render node, or, empty,
// none left of it, every pass folded.
struct PassBlock {
  // The product frame.
  ProductFrame product;
  // Its passes, [first, end); empty for none left.
  device::PassBatch passes{.first = 0, .end = 0};
  // T, the render node's film interval as the coordinator chose it when it
  // sized the block: how often the render node sends a partial film of each
  // product frame from now on, above 0.
  std::chrono::duration<double> film_interval{kFirstFilmInterval};
};

// kFilmReady: the render node has a partial film of a product frame to
// send.
struct FilmReady {
  // The product frame.
  ProductFrame product;
};

// kFilmSend: the coordinator lets the render node send its partial film of
// a product frame.
struct FilmGrant {
  // The product frame.
  ProductFrame product;
};

// kHeartbeat from a render node: it is there, and how far its devices
// have got with the current frame, which the coordinator's progress counts
// between two films (include/umbra/coordinator/product_progress.h). The
// coordinator's heartbeat carries nothing.
struct NodeHeartbeat {
  // The frame its feeds are of.
  std::uint32_t frame = 0;
  // For each product of the frame, by its index, the passes its devices
  // have finished so far, sent in a film or not: it only grows.
  std::vector<std::uint64_t> finished;
};

// kFilmHeader: the head of a partial film.
struct FilmHead {
  // The product frame.
  ProductFrame product;
  // The passes its means average, as ranges.
  device::PassRanges ranges;
  // The floats of its count plane and its vars' planes, which its chunks
  // carry.
  std::uint64_t floats = 0;
};

// kFilmChunk: the next bytes of a partial film's planes.
struct FilmChunk {
  // The product frame.
  ProductFrame product;
  // The bytes, viewed in the received message: valid until the
  // connection's next Receive.
  std::span<const std::byte> bytes;
};

// kLeave: the render node leaves the run.
struct NodeLeave {
  // Why, for the coordinator's warning.
  std::string reason;
  // The error that made it leave, as a device that failed gave it; empty
  // for none.
  std::string message;
  // The figures of the frame it leaves, when it leaves cleanly, its films
  // sent; none otherwise.
  std::optional<RenderNodeFigures> figures;
};

// Sends the message on `connection`; fails as Connection::Send does.
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const RunMessage& run);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const NodeJoin& join);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const Refusal& refusal);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const FrameAnnouncement& frame);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const CommittedFrame& committed);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const PassRequest& request);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const PassBlock& block);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const FilmReady& ready);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const FilmGrant& grant);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const NodeLeave& leave);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const NodeHeartbeat& heartbeat);
[[nodiscard]] std::expected<void, core::Error> Send(
    cluster::Connection& connection, const RenderNodeFigures& figures);

// A partial film going out, one message at a time, so that a sender may
// send others between two of its messages: its header, then its planes, the
// count plane and then the vars' planes in its layout's order, viewed in
// place, in chunks of at most kFilmChunkBytes that each end on a pixel. The
// planes must outlive it.
class FilmSender {
 public:
  // The film of `product`, of the passes of `ranges`, whose count plane is
  // `counts` and whose vars' planes are `vars` (device::FilmBuffers).
  FilmSender(ProductFrame product, device::PassRanges ranges,
             std::span<const float> counts UMBRA_LIFETIME_CAPTURE_BY_THIS,
             std::span<const device::FilmVar> vars
                 UMBRA_LIFETIME_CAPTURE_BY_THIS);

  // Sends its next message on `connection`; gives true once it has sent its
  // last. Fails as Connection::Send does; the messages sent before then are
  // lost with the connection.
  [[nodiscard]] std::expected<bool, core::Error> SendNext(
      cluster::Connection& connection);

 private:
  // Sends the header, or the next chunk, on `connection`.
  [[nodiscard]] std::expected<void, core::Error> SendHeader(
      cluster::Connection& connection) const;
  [[nodiscard]] std::expected<void, core::Error> SendChunk(
      cluster::Connection& connection);
  // Moves next_ past the planes sent whole.
  void SkipSent();

  // One plane going out.
  struct PlaneBytes {
    // Its bytes not yet sent: whole pixels.
    std::span<const std::byte> rest;
    // The bytes of one of its pixels, 4 per channel: no chunk ends within
    // one.
    std::size_t pixel = sizeof(float);
  };

  ProductFrame product_;
  device::PassRanges ranges_;
  // Each plane, in order; next_ the first that has bytes not yet sent.
  std::vector<PlaneBytes> rest_;
  std::size_t next_ = 0;
  // What goes out next.
  enum class Part : std::uint8_t { kHeader, kChunk };
  Part part_ = Part::kHeader;
};

// Sends the partial film of `product` on `connection`, whole, as a
// FilmSender does, with nothing between its messages. Fails as
// Connection::Send does.
[[nodiscard]] std::expected<void, core::Error> SendFilm(
    cluster::Connection& connection, ProductFrame product,
    const device::PassRanges& ranges, const device::FilmBuffers& film);

// Reads the payload of a message of its kind.
[[nodiscard]] std::expected<RunMessage, core::Error> ReadRun(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<NodeJoin, core::Error> ReadJoin(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<Refusal, core::Error> ReadRefusal(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FrameAnnouncement, core::Error> ReadFrame(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<CommittedFrame, core::Error> ReadCommitted(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<PassRequest, core::Error> ReadPassRequest(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<PassBlock, core::Error> ReadBlock(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FilmReady, core::Error> ReadFilmReady(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FilmGrant, core::Error> ReadFilmGrant(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<NodeLeave, core::Error> ReadLeave(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<NodeHeartbeat, core::Error> ReadHeartbeat(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<RenderNodeFigures, core::Error> ReadFigures(
    std::span<const std::byte> payload);
[[nodiscard]] std::expected<FilmHead, core::Error> ReadFilmHead(
    std::span<const std::byte> payload);
// The chunk views `payload`, which must outlive it.
[[nodiscard]] std::expected<FilmChunk, core::Error> ReadFilmChunk(
    std::span<const std::byte> payload UMBRA_LIFETIMEBOUND);

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_PROTOCOL_H_
