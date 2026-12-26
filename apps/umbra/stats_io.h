// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How much a run read, wrote and received, and how long it waited for that: the
// IO that `umbra stats` adds up, shows and compares (apps/umbra/stats_view.h,
// apps/umbra/stats_compare.h).
//
// The problem. A phase that takes long may be computing, or may stand still
// while a disk or a network delivers data (include/umbra/base/machine/io_wait.h
// explains IO, and how it is measured). The report of a frame says so, but in
// pieces: one for each render node and one for each image. The user wants to
// know it for the frame, and for the run.
//
// What a report holds. Four kinds of IO (apps/umbra/diagnostics.md):
//
// - `load`, for each render node: the time that loading the stage was blocked
//   on IO, and the bytes read and written meanwhile, on disks and over network
//   mounts. Only the first frame that a render node rendered has one;
// - `write`, for each product: the same figures of writing its file;
// - `received_bytes`, for each render node: the bytes that the coordinator node
//   received from it. Most are partial films, the images on their way to be
//   added up (include/umbra/contract/pass/product_passes.h);
// - `checkpoints`: the same figures of writing each checkpoint, a file from
//   which the run can go on after its process has ended
//   (include/umbra/coordinator/checkpoint/checkpoint.h).
//
// Checkpoints stand apart. A thread of its own writes one every 15 minutes,
// while the render goes on (src/coordinator/run/checkpoints.h). So a slow one
// tells of a slow disk, and seldom explains a slow frame. FrameIo leaves them
// out, and so do the comparison and the JSON of the totals. A report holds
// those whose write ended since the report of the frame before. The checkpoint
// that a run writes as it suspends or fails comes after its last report, so no
// report holds it.
//
// Adding up. The IO of a frame is the sum of its loads, the sum of its writes
// and the sum of its received bytes. The IO of a run is the sum of its frames'.
// Some figures may be missing: a machine without a network mount has no bytes
// of one. A sum skips a missing figure. A sum in which every figure is missing
// is missing too, and not zero, since zero would say that somebody measured.
//
// Rates. A total of bytes does not tell whether a disk is slow. Bytes per
// second do, when the time is the right one:
//
// - For a load or a write, it is the time blocked on IO. A load that read 1.2
//   GiB and was blocked for 0.5 s moved 2.6 GB/s while blocked. The bytes over
//   a network mount are those of the whole machine, so other programs' traffic
//   counts too.
// - For the received bytes, it is the render's time, because the partial films
//   arrive all along it.
//
// Sampled waits. Linux misses most waits on a FUSE or virtiofs mount, so umbra
// also samples those of its own threads
// (include/umbra/base/machine/thread_wait.h). A report holds the sampled times
// beside the time that Linux gives. They may count the same wait, so they do
// not add up. The text shows the largest of them as the time blocked. The JSON
// of the totals keeps the time that Linux gives, as the report names it.
//
// The mark. The time blocked is marked when it is a large part of its phase, or
// when a hint names it (apps/umbra/stats_marks.h). For a sum, both times are
// summed: the time blocked, and the time of the phases. A mark asks for a phase
// of a second or more. For a sum, that is the mean time of a load, a write or a
// checkpoint. So many short writes earn no mark by adding up:
//
//   4 writes of 0.4 s, each blocked 0.15 s
//     38% of the time is blocked, but the mean write takes 0.4 s: no mark

#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "stats_fields.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::stats {

// The IO of a load, a write or a checkpoint, or their sum. Each figure is
// absent when no report holds it.
struct PhaseIo {
  // The time blocked on IO, as Linux gives it. The JSON of the totals holds it.
  std::optional<Seconds> blocked;
  // The time blocked on IO that the text shows: `blocked`, or a sampled time
  // that is larger.
  std::optional<Seconds> waited;
  // The time of the phases whose `waited` is known.
  std::optional<Seconds> time;
  // How many phases `time` sums.
  std::uint64_t phases = 0;
  // Whether a hint says that the phase was blocked on IO. Over a sum,
  // whether a hint says so of any of them.
  Attention hinted = Attention::kNormal;
  // The bytes read from the disk.
  std::optional<base::quantity::Bytes> read_bytes;
  // The bytes written to the disk.
  std::optional<base::quantity::Bytes> written_bytes;
  // The bytes read from the machine's NFS and SMB mounts.
  std::optional<base::quantity::Bytes> network_read_bytes;
  // The bytes written to the machine's NFS and SMB mounts.
  std::optional<base::quantity::Bytes> network_written_bytes;
};

// The IO of a frame, or of several frames summed.
struct FrameIo {
  // The render nodes' loads of the stage, summed.
  PhaseIo load;
  // The products' writes, summed.
  PhaseIo write;
  // The bytes the coordinator node received from the render nodes.
  std::optional<base::quantity::Bytes> received_bytes;
};

// The checkpoints that the report of a frame holds, or those of several frames
// summed.
struct Checkpoints {
  // How many there are.
  std::uint64_t count = 0;
  // The time of writing them, summed.
  Seconds time{};
  // The page faults that read the disk meanwhile. Absent when no report holds
  // them.
  std::optional<std::uint64_t> major_faults;
  // Their IO, summed.
  PhaseIo io;
};

// One figure of a FrameIo, with its names. It is a time or a size, so one of
// the two is absent. Both are, when the FrameIo lacks the figure.
struct IoFigure {
  // Its name in the JSON of the totals: "load_read_bytes".
  std::string_view name;
  // Its label on a line of text: "load read".
  std::string_view label;
  // Its value in the JSON, when it is a time.
  std::optional<Seconds> time;
  // Its value on a line of text, when it is a time (PhaseIo::waited).
  std::optional<Seconds> text_time;
  // Its value, when it is a size.
  std::optional<base::quantity::Bytes> bytes;
  // Whether it is marked. A size never is.
  Attention attention = Attention::kNormal;
};

// How many figures a FrameIo has: the 5 of the load, the 5 of the write, and
// the bytes received.
inline constexpr std::size_t kIoFigures = 11;

// The IO of `phase`, a `load`, a `write` or a checkpoint of a report. The phase
// does not hold the frame's hints, so `hinted` stays kNormal.
[[nodiscard]] PhaseIo PhaseIoOf(const base::bridge::json::Value& phase);

// The IO of the frame that `report` reports.
[[nodiscard]] FrameIo FrameIoOf(const base::bridge::json::Value& report);

// The checkpoints that `report` holds.
[[nodiscard]] Checkpoints CheckpointsOf(
    const base::bridge::json::Value& report);

// Adds `frame` to `sum`.
void Accumulate(Checkpoints& sum, const Checkpoints& frame);

// Adds `frame` to `sum`. A figure absent from `frame` leaves `sum`'s as it
// is.
void Accumulate(FrameIo& sum, const FrameIo& frame);

// The figures of `frame`: the load's, the write's, then the bytes received.
// The order is the same for every frame, so two frames can be compared figure
// by figure.
[[nodiscard]] std::array<IoFigure, kIoFigures> IoFiguresOf(
    const FrameIo& frame);

// The members of a JSON object for the figures `frame` holds, named as in
// IoFiguresOf.
[[nodiscard]] base::bridge::json::Object IoMembers(const FrameIo& frame);

// The line of a load's or a write's IO: its time blocked, its major faults
// when given (include/umbra/base/machine/io_wait.h), the bytes it read and
// wrote, and the rate of all those bytes over the time blocked. Network bytes
// that are zero are left out, and so is the rate when the time is zero:
//
//   blocked 312 ms, 1,204 major faults, 41 MiB read, 0 B written,
//   137.8 MB/s while blocked
//
// The time blocked is marked as `lines` draws its marks. No counter holds the
// bytes of a FUSE or virtiofs mount. So a phase that was blocked there and
// moved no byte that is counted has no rate either.
[[nodiscard]] std::string IoLine(const Lines& lines, const PhaseIo& phase,
                                 std::optional<std::uint64_t> major_faults);

// The line of `checkpoints`: how many there are, the time of writing them, and
// their IO as IoLine writes it. Empty without any:
//
//   2 in 4.00 s, blocked 3.00 s, 0 major faults, 0 B read, 512 MiB written,
//   178.9 MB/s while blocked
[[nodiscard]] std::string CheckpointsLine(const Lines& lines,
                                          const Checkpoints& checkpoints);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
