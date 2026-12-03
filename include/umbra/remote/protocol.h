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
//   kRun: scene, settings, frames, T     ──────►  opens the stage
//                                        ◄──────  kJoin: host, devices, load
//   kAccepted                            ──────►
//   kFrame: number, time code, products  ──────►  syncs, commits
//                                        ◄──────  kCommitted
//                                        ◄──────  kBlockRequest: the frame
//   kBlock: product frame, passes        ──────►  its feed takes them
//          ...                                    the product's last block
//                                        ◄──────  kFilmHeader, kFilmChunk...
//   kEnd, after the last frame           ──────►
//
// A product frame, one render product at one frame, is named on the wire
// by the frame's number in the run and the product's index in the
// RenderSettings' order. A block is a range of its passes (see
// include/umbra/remote/blocks.h), and an empty block of a product frame
// says that it has no pass left for the render node, which then finishes
// what it holds of it. A partial film is the merge of the render node's
// devices' films of a product frame, the running mean of each var over the
// passes of its ranges (include/umbra/device/film.h): its header first,
// then its planes, raw float32 as the film lays them out, in chunks of at
// most kFilmChunkBytes, so that no message on the connection waits behind
// a whole film.
//
// Every number is little-endian, as src/remote/wire.h writes it, so that a
// coordinator and a render node may be of different architectures. A
// payload that does not read as its kind's fails with kInvalidArgument.

#ifndef UMBRA_REMOTE_PROTOCOL_H_
#define UMBRA_REMOTE_PROTOCOL_H_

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
#include "umbra/device/pass_ranges.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote {

// The most bytes of planes a kFilmChunk carries: small against the
// connection's largest message, and against the time a heartbeat may wait
// for it to leave.
inline constexpr std::uint64_t kFilmChunkBytes = std::uint64_t{1} << 18U;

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
  // T: how often the render node sends a partial film of a product frame.
  std::chrono::duration<double> film_interval{1.0};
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

// kCommitted: the render node's devices have committed the frame.
struct CommittedFrame {
  // The frame's number.
  std::uint32_t frame = 0;
};

// kBlockRequest: the render node asks for passes of the current frame.
struct PassRequest {
  // The frame it renders, which the request confirms.
  std::uint32_t frame = 0;
};

// kBlock: passes of a product frame handed to a render node, or, empty,
// none left of it for the render node.
struct PassBlock {
  // The product frame.
  ProductFrame product;
  // Its passes, [first, end); empty for none left.
  device::PassBatch passes{.first = 0, .end = 0};
};

// kFilmHeader: the head of a partial film.
struct FilmHead {
  // The product frame.
  ProductFrame product;
  // The passes its means average, as ranges.
  device::PassRanges ranges;
  // The floats of its planes, which its chunks carry.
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

// Sends the partial film of `product` on `connection`: its header, with
// `ranges`, then `planes`, the film's planes in its layout's order, viewed
// in place, in chunks of at most kFilmChunkBytes. Fails as Connection::Send
// does; the chunks sent before then are lost with the connection.
[[nodiscard]] std::expected<void, core::Error> SendFilm(
    cluster::Connection& connection, ProductFrame product,
    const device::PassRanges& ranges, std::span<const device::FilmVar> planes);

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
[[nodiscard]] std::expected<FilmHead, core::Error> ReadFilmHead(
    std::span<const std::byte> payload);
// The chunk views `payload`, which must outlive it.
[[nodiscard]] std::expected<FilmChunk, core::Error> ReadFilmChunk(
    std::span<const std::byte> payload UMBRA_LIFETIMEBOUND);

}  // namespace umbra::remote

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_PROTOCOL_H_
