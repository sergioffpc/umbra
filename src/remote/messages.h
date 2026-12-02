// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The payloads of the messages a coordinator and its workers exchange once
// their connections are open (include/umbra/cluster/message.h names the
// kinds; include/umbra/remote/workers.h tells the run they make up), with
// the fields of src/remote/wire.h. The change set's own layout is in
// src/remote/change_set_wire.h.
//
//   kind           connection  from         payload
//   kJoin          control     worker       host, device names
//   kHeartbeat     control     both         nothing
//   kChangeSet     data        coordinator  frame, when to commit, the
//                                           change set
//   kCommitted     control     worker       work time, bytes held
//   kProduct       control     coordinator  product, frame, frame parameters
//   kBlockRequest  control     worker       product, passes wanted, taken
//   kBlock         control     coordinator  product, first pass, end
//   kFilm          data        worker       product, passes, work, each
//                                           device's render time, floats,
//                                           means
//   kFailure       control     worker       message
//   kEnd           control     coordinator  nothing
//   kLeave         control     worker       product, taken, ranges returned
//   kFilmRequest   control     coordinator  product, request
//   kFilmCopy      data        worker       product, request, ranges held,
//                                           floats, means
//
// A product is numbered by the coordinator, from 0, in the order of its run,
// so that a message about one product is never taken for another's. A frame
// is numbered by the commits, from 0: a change set, a snapshot included,
// carries the frame it brings a worker's devices to, and a product the frame
// it belongs to, which the worker's devices commit to before rendering it
// (include/umbra/remote/workers.h).

#ifndef UMBRA_REMOTE_MESSAGES_H_
#define UMBRA_REMOTE_MESSAGES_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/device/film.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/remote/liveness.h"
#include "wire.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::remote::internal {

// kJoin: who a worker is.
struct JoinMessage {
  // Its machine's host name, for people.
  std::string host;
  // The names of its devices ("cpu0", "gpu0"), in the order it merges their
  // films.
  std::vector<std::string> devices;
};

// When a worker's devices commit a change set.
enum class CommitWhen : std::uint8_t {
  // As they move to its frame: before the first product of that frame, or
  // of a later one, they render.
  kWithItsFrame,
  // As soon as it has arrived: a worker sent no product yet, which renders
  // nothing until it has.
  kAtOnce,
};

// The fields of kChangeSet before the change set itself.
struct ChangeSetHeader {
  // The frame the change set brings the devices to.
  std::uint32_t frame = 0;
  // See CommitWhen.
  CommitWhen commit = CommitWhen::kWithItsFrame;
};

// kChangeSet, as a worker reads its header.
struct ChangeSetMessage {
  // Its header.
  ChangeSetHeader header;
  // The change set, as src/remote/change_set_wire.h lays it out, viewing the
  // payload.
  std::span<const std::byte> changes;
};

// kCommitted: what a worker's commit took.
struct CommittedMessage {
  // From the change set's arrival, whole, to the end of its devices'
  // commits: the worker's work, apart from the network's.
  std::chrono::nanoseconds work{0};
  // The bytes its devices hold after the commit, summed.
  std::uint64_t held_bytes = 0;
};

// kProduct, as a worker reads it: a render product's frame parameters.
struct ProductMessage {
  // The product's number in the run.
  std::uint32_t product = 0;
  // The number of the frame it belongs to.
  std::uint32_t frame_number = 0;
  // Its frame parameters, but its vars, which `vars` holds, and its copy
  // request, which is null: the worker points it at a request of its own,
  // which it raises when the coordinator asks for its film (kFilmRequest).
  device::FrameParameters frame;
  // Its vars, the source and channels of each, in order; their pixels are
  // empty, for the worker to point at buffers of its own.
  std::vector<device::FilmVar> vars;
};

// kBlockRequest: a worker asks for a block of passes.
struct BlockRequest {
  // The product it renders.
  std::uint32_t product = 0;
  // The passes it asks for, at least 1.
  std::uint32_t wanted = 1;
  // The passes of the product its devices have taken so far: its progress.
  std::uint64_t taken = 0;
};

// kBlock: the coordinator's answer to a request.
struct BlockMessage {
  // The product it is a block of.
  std::uint32_t product = 0;
  // The passes; empty when the product has none left to hand out.
  device::PassBatch block{.first = 0, .end = 0};
};

// kLeave: a worker leaves the run.
struct LeaveMessage {
  // The product it rendered last; its film of that product has gone out
  // before the leave.
  std::uint32_t product = 0;
  // The passes of that product its devices took, every one of them
  // rendered: the first `taken` passes of its blocks, in the order they
  // arrived.
  std::uint64_t taken = 0;
  // The rest of the blocks it holds, which it did not render, in the order
  // they arrived.
  std::vector<device::PassBatch> returned;
};

// The fields of kFilm before its means.
struct FilmHeader {
  // The product it is the film of.
  std::uint32_t product = 0;
  // The passes its means average; 0 when the worker rendered none.
  std::uint64_t passes = 0;
  // The worker's render of the product, on its machine: from its start to
  // its devices' films, before their merge and the send.
  std::chrono::nanoseconds work{0};
  // Each of its devices' time rendering the product's batches, in the order
  // of its devices: the time of every batch their BatchLogs recorded. Unlike
  // `work`, it leaves out the time a device waits for a block or has none.
  std::vector<std::chrono::nanoseconds> rendering;
  // The floats of its means that follow: the film layout's, or 0 when it
  // rendered no pass.
  std::uint64_t floats = 0;
};

// kFilm, as the coordinator reads it.
struct FilmMessage {
  // Its fields.
  FilmHeader header;
  // Its means, as FilmLayout lays them out: header.floats of them, in the
  // payload, valid until the connection's next Receive.
  std::span<const std::byte> means;
};

// kFilmRequest: the coordinator asks a worker for its film of a product so
// far, for a checkpoint (include/umbra/remote/workers.h).
struct FilmRequest {
  // The product, or the stint of one, the worker was sent.
  std::uint32_t product = 0;
  // The checkpoint's copy request it stands for, numbered by the product's
  // device::CopyRequest on the coordinator: the copy that answers carries
  // it back.
  std::uint64_t request = 0;
};

// The fields of kFilmCopy before its means.
struct FilmCopyHeader {
  // The product it is a copy of the film of.
  std::uint32_t product = 0;
  // The request it answers (FilmRequest::request).
  std::uint64_t request = 0;
  // The passes its means average, as sorted ranges, none touching another
  // (device::PassRanges): not the first passes of the worker's blocks, since
  // its devices copy their films between batches of their own.
  std::vector<device::PassBatch> ranges;
  // The floats of its means that follow: the film layout's, or 0 when it
  // holds no pass.
  std::uint64_t floats = 0;
};

// kFilmCopy, as the coordinator reads it.
struct FilmCopyMessage {
  // Its fields.
  FilmCopyHeader header;
  // Its means, as FilmLayout lays them out: header.floats of them, in the
  // payload, valid until the connection's next Receive.
  std::span<const std::byte> means;
};

// Sends the message of `kind` whose payload `payload` wrote.
[[nodiscard]] std::expected<void, core::Error> SendWritten(
    cluster::Connection& connection, cluster::MessageKind kind,
    WireWriter& payload);

// Sends a message of `kind` with no payload.
[[nodiscard]] std::expected<void, core::Error> SendEmpty(
    cluster::Connection& connection, cluster::MessageKind kind);

// How long a thread of either end waits for a message, or for a worker to
// connect, before it looks again at whether to stop: short against a
// person waiting for the end of a run, long against the cost of a wake-up.
inline constexpr std::chrono::milliseconds kPoll{250};

// The body of either end's heartbeat thread: sends a heartbeat on each
// connection `controls` gives, every kHeartbeatInterval of `clock`, which
// it looks at every kPoll, until `stop`, which interrupts the wait between
// two looks at once (include/umbra/remote/liveness.h). A heartbeat not sent
// is logged at debug level only: the connection's reader finds it closed.
void SendHeartbeats(
    const std::stop_token& stop,
    const std::function<std::vector<cluster::Connection*>()>& controls,
    const Clock& clock);

// Each Write* writes the payload of its kind into `out`; each Read* reads
// it from `payload`, and fails with kOutOfRange when the payload is cut
// short, holds more than the message, or holds a value no field takes.

// See above: kJoin.
void WriteJoin(const JoinMessage& join, WireWriter& out);
// See above: kJoin.
[[nodiscard]] std::expected<JoinMessage, core::Error> ReadJoin(
    std::span<const std::byte> payload);

// See above: kCommitted.
void WriteCommitted(const CommittedMessage& committed, WireWriter& out);
// See above: kCommitted.
[[nodiscard]] std::expected<CommittedMessage, core::Error> ReadCommitted(
    std::span<const std::byte> payload);

// See above: kChangeSet's header, which the change set follows.
void WriteChangeSetHeader(const ChangeSetHeader& header, WireWriter& out);
// See above: kChangeSet, its header read, the change set viewing `payload`.
[[nodiscard]] std::expected<ChangeSetMessage, core::Error> ReadChangeSetHeader(
    std::span<const std::byte> payload UMBRA_LIFETIMEBOUND);

// See above: kProduct, of the product numbered `product` of frame
// `frame_number`, rendered with `frame`, whose vars' pixels are left out.
void WriteProduct(std::uint32_t product, std::uint32_t frame_number,
                  const device::FrameParameters& frame, WireWriter& out);
// See above: kProduct.
[[nodiscard]] std::expected<ProductMessage, core::Error> ReadProduct(
    std::span<const std::byte> payload);

// See above: kBlockRequest.
void WriteBlockRequest(const BlockRequest& request, WireWriter& out);
// See above: kBlockRequest.
[[nodiscard]] std::expected<BlockRequest, core::Error> ReadBlockRequest(
    std::span<const std::byte> payload);

// See above: kBlock.
void WriteBlock(const BlockMessage& block, WireWriter& out);
// See above: kBlock.
[[nodiscard]] std::expected<BlockMessage, core::Error> ReadBlock(
    std::span<const std::byte> payload);

// See above: kFilm, its header, then `means`, viewed in place, as many
// floats as the header says.
void WriteFilm(const FilmHeader& header,
               std::span<const float> means UMBRA_LIFETIME_CAPTURE_BY(out),
               WireWriter& out);
// See above: kFilm, whose means view `payload`; fails too when the means
// are not as many floats as the header says.
[[nodiscard]] std::expected<FilmMessage, core::Error> ReadFilm(
    std::span<const std::byte> payload UMBRA_LIFETIMEBOUND);

// See above: kFilmRequest.
void WriteFilmRequest(const FilmRequest& request, WireWriter& out);
// See above: kFilmRequest.
[[nodiscard]] std::expected<FilmRequest, core::Error> ReadFilmRequest(
    std::span<const std::byte> payload);

// See above: kFilmCopy, its header, then `means`, viewed in place, as many
// floats as the header says.
void WriteFilmCopy(const FilmCopyHeader& header,
                   std::span<const float> means UMBRA_LIFETIME_CAPTURE_BY(out),
                   WireWriter& out);
// See above: kFilmCopy, whose means view `payload`; fails too when the
// means are not as many floats as the header says.
[[nodiscard]] std::expected<FilmCopyMessage, core::Error> ReadFilmCopy(
    std::span<const std::byte> payload UMBRA_LIFETIMEBOUND);

// See above: kLeave.
void WriteLeave(const LeaveMessage& leave, WireWriter& out);
// See above: kLeave.
[[nodiscard]] std::expected<LeaveMessage, core::Error> ReadLeave(
    std::span<const std::byte> payload);

// See above: kFailure, what failed, for the coordinator's error.
void WriteFailure(std::string_view message, WireWriter& out);
// See above: kFailure.
[[nodiscard]] std::expected<std::string, core::Error> ReadFailure(
    std::span<const std::byte> payload);

}  // namespace umbra::remote::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_REMOTE_MESSAGES_H_
