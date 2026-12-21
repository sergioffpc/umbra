// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The IO of a run that `umbra stats` sums and compares
// (apps/umbra/stats_view.h, apps/umbra/stats_compare.h). A frame's report
// holds three kinds of IO (apps/umbra/diagnostics.md):
// - each render node's `load` of the stage, with the time it was blocked
//   on IO, and the bytes it read and wrote on the disk and over network
//   mounts;
// - each product's `write`, with the same figures;
// - each render node's `received_bytes`: its films, as the coordinator node
//   received them.
//
// A frame's IO sums its loads, its writes and its films. A run's IO sums
// its frames'. A figure that no report holds stays absent, so a run without
// network mounts shows no network bytes.
//
// A rate of bytes per second tells whether a disk or a link held a phase
// back. A load's or a write's is the bytes it moved over its time blocked
// on IO. Its network bytes are the machine's, so other processes' traffic
// on the same mounts counts too. The films' rate is their bytes over the
// render's time, while they were sent.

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

// The IO of a load or a write, or their sum. Each figure is absent when no
// report holds it.
struct PhaseIo {
  // The time blocked on IO.
  std::optional<Seconds> blocked;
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

// One figure of a FrameIo, as the comparison and the JSON name it. It holds
// a time or a size, and is absent when the FrameIo lacks it.
struct IoFigure {
  // Its name in the JSON of the totals: "load_read_bytes".
  std::string_view name;
  // Its label on a line of text: "load read".
  std::string_view label;
  // Its value, when it is a time.
  std::optional<Seconds> time;
  // Its value, when it is a size.
  std::optional<base::quantity::Bytes> bytes;
};

// The figures of a FrameIo: each phase's, then the films'.
inline constexpr std::size_t kIoFigures = 11;

// The IO of one load or write.
[[nodiscard]] PhaseIo PhaseIoOf(const base::bridge::json::Value& phase);

// The IO of the frame that `report` reports.
[[nodiscard]] FrameIo FrameIoOf(const base::bridge::json::Value& report);

// Adds `frame` to `sum`. A figure absent from `frame` leaves `sum`'s as it
// is.
void Accumulate(FrameIo& sum, const FrameIo& frame);

// The figures of `frame`, in a fixed order.
[[nodiscard]] std::array<IoFigure, kIoFigures> IoFiguresOf(
    const FrameIo& frame);

// The members of a JSON object for the figures `frame` holds, named as in
// IoFiguresOf.
[[nodiscard]] base::bridge::json::Object IoMembers(const FrameIo& frame);

// The line of a load's or a write's IO: its time blocked, its major faults
// when given, the bytes it read and wrote, and their rate while blocked.
// Network bytes that are zero are left out:
//
//   blocked 312 ms, 1,204 major faults, 41 MiB read, 0 B written,
//   137.8 MB/s while blocked
[[nodiscard]] std::string IoLine(const PhaseIo& phase,
                                 std::optional<std::uint64_t> major_faults);

}  // namespace umbra::stats

UMBRA_ASSUME_NONNULL_END
