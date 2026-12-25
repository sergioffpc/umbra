// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` reads, adds up and lays out a run's IO. What the figures
// are is in apps/umbra/stats_io.h.
//
// 1. Reading. A load, a write and a checkpoint have the same four figures of
//    bytes. One
//    table, kBytesFields, holds for each its name in a report, its label on a
//    line and its place in PhaseIo. The code that reads, adds or writes them
//    goes through the table.
// 2. Adding up. A sum starts out absent. It becomes present with the first
//    figure that is added to it.
// 3. The rate of a phase. It takes all the bytes that the phase moved: read and
//    written, on disks and over the network.

#include "stats_io.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "stats_fields.h"
#include "stats_marks.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Value;

// A byte figure of a phase.
struct BytesField {
  // The figure's name in a load or a write of a report.
  std::string_view name;
  // The figure's label on the line of its phase.
  std::string_view line_label;
  // The figure's member of PhaseIo.
  std::optional<base::quantity::Bytes> PhaseIo::* member;
};

// The byte figures of a phase, in the order they show.
constexpr std::array<BytesField, 4> kBytesFields = {
    BytesField{
        .name = "read_bytes",
        .line_label = "read",
        .member = &PhaseIo::read_bytes,
    },
    BytesField{
        .name = "written_bytes",
        .line_label = "written",
        .member = &PhaseIo::written_bytes,
    },
    BytesField{
        .name = "network_read_bytes",
        .line_label = "read from network mounts",
        .member = &PhaseIo::network_read_bytes,
    },
    BytesField{
        .name = "network_written_bytes",
        .line_label = "written to network mounts",
        .member = &PhaseIo::network_written_bytes,
    },
};

// Adds `value` to `sum`. An absent `value` changes nothing. An absent `sum`
// becomes `value`.
template <typename T>
void AddTo(std::optional<T>& sum, std::optional<T> value) {
  if (value.has_value()) {
    sum = sum.value_or(T{}) + *value;
  }
}

// Adds `phase` to `sum`.
void AccumulatePhase(PhaseIo& sum, const PhaseIo& phase) {
  AddTo(sum.blocked, phase.blocked);
  AddTo(sum.waited, phase.waited);
  AddTo(sum.time, phase.time);
  sum.phases += phase.phases;
  sum.hinted = Either(sum.hinted, phase.hinted);
  for (const BytesField& field : kBytesFields) {
    AddTo(sum.*field.member, phase.*field.member);
  }
}

// The bytes `phase` moved, read and written, on the disk and over the
// network. Absent when it holds no byte figure.
std::optional<base::quantity::Bytes> MovedBytes(const PhaseIo& phase) {
  std::optional<base::quantity::Bytes> moved;
  for (const BytesField& field : kBytesFields) {
    AddTo(moved, phase.*field.member);
  }
  return moved;
}

// `bytes`, or absent when it is zero.
std::optional<base::quantity::Bytes> NonZero(
    std::optional<base::quantity::Bytes> bytes) {
  return bytes.value_or(base::quantity::Bytes()) > base::quantity::Bytes()
             ? bytes
             : std::nullopt;
}

// Whether the time that `phase` was blocked is marked. A sum goes by the means
// of its phases, since the mean has to reach a second.
Attention BlockedAttention(const PhaseIo& phase) {
  const double phases =
      static_cast<double>(std::max<std::uint64_t>(phase.phases, 1));
  const auto mean = [phases](Seconds sum) { return sum / phases; };
  return Either(phase.hinted, WaitingOf(phase.waited.transform(mean),
                                        phase.time.transform(mean)));
}

// The time that `phase`, a load, a write or a checkpoint of a report, was
// blocked on IO: what Linux gives, or the larger of the sampled times when that
// is larger still.
std::optional<Seconds> WaitedOf(const Value& phase) {
  const std::optional<Seconds> blocked = TimeOf(phase, "blocked_seconds");
  const Seconds sampled = std::max(
      TimeOf(phase, "sampled_disk_blocked_seconds").value_or(Seconds()),
      TimeOf(phase, "sampled_network_blocked_seconds").value_or(Seconds()));
  return sampled > blocked.value_or(Seconds()) ? sampled : blocked;
}

// The rate of the bytes that `phase` moved over the time it was blocked. Empty
// when it moved none and the time is a sampled one: the bytes then went over a
// mount that no counter covers, and a rate of zero would be false.
std::string BlockedRate(const PhaseIo& phase) {
  const std::optional<base::quantity::Bytes> moved = MovedBytes(phase);
  return BytesRatePart(phase.waited == phase.blocked ? moved : NonZero(moved),
                       phase.waited, "while blocked");
}

// The names and the labels of a phase's figures: its time blocked, then
// each figure of kBytesFields, in order.
struct PhaseNames {
  // The names in the JSON of the totals.
  std::array<std::string_view, kBytesFields.size() + 1> names;
  // The labels on a line of a comparison.
  std::array<std::string_view, kBytesFields.size() + 1> labels;
};

// The names of the figures of a load, and of a write.
constexpr PhaseNames kLoadNames = {
    .names =
        {
            "load_blocked_seconds",
            "load_read_bytes",
            "load_written_bytes",
            "load_network_read_bytes",
            "load_network_written_bytes",
        },
    .labels =
        {
            "load blocked",
            "load read",
            "load written",
            "load network read",
            "load network written",
        },
};
constexpr PhaseNames kWriteNames = {
    .names =
        {
            "write_blocked_seconds",
            "write_read_bytes",
            "write_written_bytes",
            "write_network_read_bytes",
            "write_network_written_bytes",
        },
    .labels =
        {
            "write blocked",
            "write read",
            "write written",
            "write network read",
            "write network written",
        },
};

// Writes the figures of `phase`, named by `names`, into `figures`.
void PhaseFigures(const PhaseNames& names, const PhaseIo& phase,
                  std::span<IoFigure> figures) {
  figures.front() = {
      .name = names.names.front(),
      .label = names.labels.front(),
      .time = phase.blocked,
      .text_time = phase.waited,
      .bytes = std::nullopt,
      .attention = BlockedAttention(phase),
  };
  for (std::size_t field = 0; field < kBytesFields.size(); ++field) {
    figures.subspan(field + 1).front() = {
        .name = names.names.at(field + 1),
        .label = names.labels.at(field + 1),
        .time = std::nullopt,
        .text_time = std::nullopt,
        .bytes = phase.*kBytesFields.at(field).member,
    };
  }
}

// A load and a write each have a time blocked and the figures of kBytesFields.
// The bytes received are one more.
static_assert(kIoFigures == (2 * (kBytesFields.size() + 1)) + 1);

}  // namespace

PhaseIo PhaseIoOf(const Value& phase) {
  PhaseIo figures;
  figures.blocked = TimeOf(phase, "blocked_seconds");
  figures.waited = WaitedOf(phase);
  if (figures.waited.has_value()) {
    figures.time = TimeOf(phase, "seconds");
    figures.phases = 1;
  }
  for (const BytesField& field : kBytesFields) {
    figures.*field.member = Size(phase, field.name);
  }
  return figures;
}

FrameIo FrameIoOf(const Value& report) {
  FrameIo frame;
  for (const Value& node : Elements(report, "render_nodes")) {
    if (const Value* const load = Child(node, "load")) {
      AccumulatePhase(frame.load, PhaseIoOf(*load));
    }
    AddTo(frame.received_bytes, Size(node, "received_bytes"));
  }
  for (const Value& product : Elements(report, "products")) {
    if (const Value* const write = Child(product, "write")) {
      AccumulatePhase(frame.write, PhaseIoOf(*write));
    }
  }
  frame.load.hinted = HintOn(report, "load-io");
  frame.write.hinted = HintOn(report, "write-io");
  return frame;
}

Checkpoints CheckpointsOf(const Value& report) {
  Checkpoints checkpoints;
  for (const Value& checkpoint : Elements(report, "checkpoints")) {
    ++checkpoints.count;
    checkpoints.time += TimeOf(checkpoint, "seconds").value_or(Seconds());
    AddTo(checkpoints.major_faults, Count(checkpoint, "major_faults"));
    AccumulatePhase(checkpoints.io, PhaseIoOf(checkpoint));
  }
  checkpoints.io.hinted = HintOn(report, "checkpoint-io");
  return checkpoints;
}

void Accumulate(Checkpoints& sum, const Checkpoints& frame) {
  sum.count += frame.count;
  sum.time += frame.time;
  AddTo(sum.major_faults, frame.major_faults);
  AccumulatePhase(sum.io, frame.io);
}

void Accumulate(FrameIo& sum, const FrameIo& frame) {
  AccumulatePhase(sum.load, frame.load);
  AccumulatePhase(sum.write, frame.write);
  AddTo(sum.received_bytes, frame.received_bytes);
}

std::array<IoFigure, kIoFigures> IoFiguresOf(const FrameIo& frame) {
  std::array<IoFigure, kIoFigures> figures{};
  constexpr std::size_t kPhaseFigures = kBytesFields.size() + 1;
  const std::span<IoFigure> all(figures);
  PhaseFigures(kLoadNames, frame.load, all.subspan(0, kPhaseFigures));
  PhaseFigures(kWriteNames, frame.write,
               all.subspan(kPhaseFigures, kPhaseFigures));
  figures.back() = {
      .name = "received_bytes",
      .label = "films received",
      .time = std::nullopt,
      .text_time = std::nullopt,
      .bytes = frame.received_bytes,
  };
  return figures;
}

base::bridge::json::Object IoMembers(const FrameIo& frame) {
  base::bridge::json::Object members;
  for (const IoFigure& figure : IoFiguresOf(frame)) {
    if (figure.time.has_value()) {
      // The JSON holds a time as a number of seconds.
      members.push_back(
          {.name = std::string(figure.name), .value = figure.time->count()});
    } else if (figure.bytes.has_value()) {
      members.push_back(
          {.name = std::string(figure.name), .value = *figure.bytes});
    }
  }
  return members;
}

std::string IoLine(const Lines& lines, const PhaseIo& phase,
                   std::optional<std::uint64_t> major_faults) {
  const auto& [read, written, network_read, network_written] = kBytesFields;
  return Joined({
      lines.Mark(DurationPart(phase.waited, "blocked"),
                 BlockedAttention(phase)),
      CountPart(major_faults, "major fault", "major faults"),
      BytesPart(phase.*read.member, read.line_label),
      BytesPart(phase.*written.member, written.line_label),
      BytesPart(NonZero(phase.*network_read.member), network_read.line_label),
      BytesPart(NonZero(phase.*network_written.member),
                network_written.line_label),
      BlockedRate(phase),
  });
}

std::string CheckpointsLine(const Lines& lines,
                            const Checkpoints& checkpoints) {
  if (checkpoints.count == 0) {
    return {};
  }
  return Joined({
      std::format("{} in {}", base::diagnostic::FormatCount(checkpoints.count),
                  Duration(checkpoints.time)),
      IoLine(lines, checkpoints.io, checkpoints.major_faults),
  });
}

}  // namespace umbra::stats
