// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats` reads, sums and lays out a run's IO. See
// apps/umbra/stats_io.h.
//
// 1. Each byte figure of a phase is read through one table, kBytesFields.
//    The table holds its name in a report and its label on a line.
// 2. A sum keeps a figure absent until a frame holds it.
// 3. A phase's rate sums every byte figure it holds, read and
//    written, on the disk and over the network.

#include "stats_io.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "stats_fields.h"
#include "umbra/base/bridge/json/json.h"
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

// Adds `value` to `sum`, which becomes present with it.
template <typename T>
void AddTo(std::optional<T>& sum, std::optional<T> value) {
  if (value.has_value()) {
    sum = sum.value_or(T{}) + *value;
  }
}

// Adds `phase` to `sum`.
void AccumulatePhase(PhaseIo& sum, const PhaseIo& phase) {
  AddTo(sum.blocked, phase.blocked);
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

// The names and the labels of a phase's figures: its time blocked, then
// each figure of kBytesFields, in order.
struct PhaseNames {
  // The names in the JSON of the totals.
  std::array<std::string_view, kBytesFields.size() + 1> names;
  // The labels on a line of a comparison.
  std::array<std::string_view, kBytesFields.size() + 1> labels;
};

// The names and the labels of a load's figures, and of a write's.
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
      .bytes = std::nullopt,
  };
  for (std::size_t field = 0; field < kBytesFields.size(); ++field) {
    figures.subspan(field + 1).front() = {
        .name = names.names.at(field + 1),
        .label = names.labels.at(field + 1),
        .time = std::nullopt,
        .bytes = phase.*kBytesFields.at(field).member,
    };
  }
}

// The figures of a FrameIo: a load's and a write's, then the films'.
static_assert(kIoFigures == (2 * (kBytesFields.size() + 1)) + 1);

}  // namespace

PhaseIo PhaseIoOf(const Value& phase) {
  PhaseIo figures;
  figures.blocked = TimeOf(phase, "blocked_seconds");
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
  return frame;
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

std::string IoLine(const PhaseIo& phase,
                   std::optional<std::uint64_t> major_faults) {
  const auto& [read, written, network_read, network_written] = kBytesFields;
  return Joined({
      DurationPart(phase.blocked, "blocked"),
      CountPart(major_faults, "major fault", "major faults"),
      BytesPart(phase.*read.member, read.line_label),
      BytesPart(phase.*written.member, written.line_label),
      BytesPart(NonZero(phase.*network_read.member), network_read.line_label),
      BytesPart(NonZero(phase.*network_written.member),
                network_written.line_label),
      BytesRatePart(MovedBytes(phase), phase.blocked, "while blocked"),
  });
}

}  // namespace umbra::stats
