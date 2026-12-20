// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the coordinator node reports of each frame once the frame is over: its
// summary line, its object of the report (`stats.<frame>.json`) and its
// hints (docs/adr/0023-phases-are-timed-and-reported.md). The coordinator node
// alone writes them. It draws on two sources:
//
// - what it measures itself: the films it folds and the products it writes;
// - each render node's own figures (kFigures,
//   include/umbra/network/protocol/render_node_figures.h).
//
// A frame is over when two things hold:
//
// 1. Its products are written.
// 2. Every render node that rendered it has sent its figures of it.
//
// A render node sends its figures of a frame as the next frame is announced,
// or as the run ends. So a frame's report comes while the next frame
// renders.
//
// A render node lost before it sends its figures has none. Its part of the
// frame is what the coordinator node measured alone:
//
// - the passes folded from its films;
// - the bytes it sent, and its rate;
// - the passes that returned as it went, and why it went.
//
// A render node that leaves cleanly sends its figures with its leave.
//
//   frame N   ──── folds ───┐ kFrame N+1
//   write N                 └─ denoise, write ─┐
//   figures of N            ◄── kFigures ──    ├─► the report of N:
//                                              ┘   summary, file, hints
//
// The summary is logged at info. Its first line names the frame's passes,
// and the render nodes and devices that rendered the frame. Each of these
// then follows on an indented line of its own:
//
// - the slowest sync and the slowest commit, each with its render node;
// - the largest peak RSS of a render node;
// - the coordinator node's own peak RSS;
// - the lost render nodes.
//
// The coordinator node evaluates the hints
// (include/umbra/contract/metric/hints.h) as this table says:
//
//   once for              on                         hints
//   the coordinator node  its own figures            memory-limit,
//                                                    memory-stall, cpu-limit,
//                                                    cpu-pressure, write-io,
//                                                    checkpoint-io
//   each render node      its figures and system     memory-limit,
//                                                    memory-stall, cpu-limit,
//                                                    cpu-pressure, load-io
//   each device of a      its render time, and the   device-throttled
//   render node           slowdowns its heartbeats
//                         said
//   each device of a      its passes, against those  device-share
//   render node           of its render node's
//                         fastest device
//   each render node's    the connection, and the    network-buffer,
//   connection            films the coordinator node retransmissions,
//                         measured                   film-interval
//   the frame             its passes                 too-few-passes
//
// The film-interval hint draws only on what the coordinator node measured of
// the render node's films (include/umbra/coordinator/run/film_interval.h).

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// The time one device of a render node ran slowed down over a frame, as
// the render node's heartbeats said
// (include/umbra/base/machine/live_devices.h). Each heartbeat that says the
// device is slowed down counts the time since the render node's heartbeat
// before.
struct DeviceSlowdowns {
  // The device, by its name on its render node.
  std::string device;
  // The time slowed down by heat.
  contract::metric::PhaseTime thermal{};
  // The time slowed down by its power cap or a power brake.
  contract::metric::PhaseTime power{};
};

// What the coordinator node measured of one render node over one frame, from
// its side of the connection.
struct NodeMeasures {
  // The passes folded from the render node's films of the frame, over every
  // product.
  base::quantity::PassTotal passes;
  // The render node's films of the frame that are folded.
  contract::film::PartialFilmCount films;
  // The bytes received from the render node over the frame, the message
  // headers included. Films make up most of them.
  base::quantity::Bytes received_bytes{0};
  // The render node's rate over the frame, in passes per second. It is the
  // passes of its folded films over the times they measured
  // (include/umbra/coordinator/run/coordinator_node.h). None before a film
  // measures one.
  std::optional<double> rate;
  // The passes the render node held that returned to render again: as it
  // went, or as a GPU of it failed and lost them.
  base::quantity::PassTotal passes_returned;
  // The render node's film interval T: the mean T of the blocks handed to
  // it over the frame. None when it was handed no block.
  std::optional<std::chrono::duration<double>> film_interval;
  // The mean cost of the render node's folded films over the frame. A
  // film's cost runs from the coordinator node's grant until the film is
  // folded whole. None when no film folded.
  std::optional<std::chrono::duration<double>> film_cost;
  // The part of film_cost spent folding the films. None when no film
  // folded.
  std::optional<std::chrono::duration<double>> folding_cost;
  // The render node's T, with the values it was chosen from, when the
  // longest T prevailed over the budget. Of the frame's blocks where it did,
  // this is the one whose budget asked for the longest T. None when the
  // longest T never prevailed.
  std::optional<FilmInterval> film_interval_held;
  // The TCP segments sent to the render node over the frame, retransmitted
  // ones included. 0 over a transport in memory.
  base::quantity::SegmentCount segments_sent;
  // The TCP segments retransmitted to the render node over the frame. 0 over
  // a transport in memory.
  base::quantity::SegmentCount segments_retransmitted;
  // The largest size the coordinator node's kernel lets the connection's
  // receive buffer grow to. None over a transport in memory.
  std::optional<base::quantity::Bytes> receive_buffer_ceiling;
  // The slowdowns of each device whose heartbeats say whether it is slowed
  // down. The devices go in the order they first said so. A device that
  // cannot tell has no entry.
  std::vector<DeviceSlowdowns> slowdowns;
};

// One render node's part of a frame.
struct RenderNodeFrame {
  // The render node's number in the run, from its join.
  base::identity::RenderNodeId number = base::identity::kNoRenderNode;
  // The render node's host, from its join.
  base::identity::HostName host;
  // The render node's devices, from its join.
  std::vector<network::protocol::NodeDevice> devices;
  // The number of devices that the frame's render data fit, as the render
  // node's kCommitted says. None when it did not commit the frame.
  std::optional<std::uint32_t> fit;
  // What the coordinator node measured of the render node.
  NodeMeasures measures;
  // The render node's own figures of the frame, as it sent them. None when
  // it was lost before it could send them, or sent none.
  std::optional<network::protocol::RenderNodeFigures> figures;
  // Whether the render node is lost during the frame: its connection closed,
  // went silent or was at fault. A render node that leaves is not lost.
  enum class Lost : std::uint8_t { kNo, kYes };
  // Whether this render node is lost during the frame.
  Lost lost = Lost::kNo;
  // Why the render node takes no part in the rest of the run, lost or left.
  // Empty when it stays.
  std::string gone;

  // How the coordinator node's lines name the render node, such as "render node
  // 2 (render-02)".
  [[nodiscard]] std::string Name() const;
};

// One product of a frame, as the coordinator node folded and wrote it.
struct ProductReport {
  // The product's file, as its lines name it.
  std::string file;
  // The pixels of the product's data window.
  base::quantity::PixelCount pixels;
  // The product's samples per pixel.
  base::quantity::SampleCount samples_per_pixel;
  // The partial films folded into the product film.
  contract::film::PartialFilmCount films;
  // The product's denoise. None when it has no denoised render var.
  std::optional<contract::metric::DenoiseStatistics> denoise;
  // The product's write.
  contract::metric::WriteStatistics write;
};

// A frame of a distributed render, once it is over.
struct FrameReport {
  // The frame's number in the run.
  base::quantity::FrameIndex frame;
  // The frame's time code. None for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The frame's render, from the first kCommitted of the frame that the
  // coordinator node received, from any render node, to its last folded
  // film. What comes before the commit, such as a render node's start,
  // counts in `time` alone. It is 0 when no render node committed the frame.
  contract::metric::PhaseTime render{};
  // The frame's whole time on the coordinator node, from its announcement to
  // the end of its last write.
  contract::metric::PhaseTime time{};
  // When the frame ended, from the start of the run.
  contract::metric::PhaseTime end{};
  // The frame's products, in the order of the RenderSettings.
  std::vector<ProductReport> products;
  // The render nodes that took part in the frame, in the order they joined.
  std::vector<RenderNodeFrame> render_nodes;
  // The coordinator node's peak RSS, read as the coordinator node makes the
  // report.
  base::quantity::Bytes peak_rss_bytes{0};
  // The state of the coordinator node's machine over the frame.
  base::machine::SystemFigures system;
  // The file system of each product's file, in product order.
  std::vector<base::machine::FileSystem> product_file_systems;
  // The checkpoints the coordinator node wrote since the report of the frame
  // before, in the order it wrote them.
  std::vector<contract::metric::CheckpointWriteStatistics> checkpoints;
  // The file system of the checkpoint's file. A local disk for a run that
  // writes no checkpoint.
  base::machine::FileSystem checkpoint_file_system;
  // The number of frames in the run. The film-interval hint's remedy reads
  // it.
  base::quantity::FrameCount run_frames{1};
  // The hints the frame's figures fire, as ReportHints returns them.
  std::vector<contract::metric::Hint> hints;
};

// The hints `report` fires, in the order of the file description's table:
//
// 1. the coordinator node's hints;
// 2. each render node's hints and its connection's, in the order the render
//    nodes joined;
// 3. too-few-passes.
[[nodiscard]] std::vector<contract::metric::Hint> ReportHints(
    const FrameReport& report);

// The summary line of `report`. See the file description.
[[nodiscard]] std::string SummaryLine(const FrameReport& report);

// The warning of the samples that the devices of `report` dropped as not
// finite: their total, and the device that dropped the most. Empty when they
// dropped none. A sample dropped comes from a fault in a shader or the
// scene, which no setting of the run tunes. So it is a warning, not a hint:
//
//   Frame 1001: 37 samples dropped as NaN or infinite (most on render node 2
//   (render-02) cpu1)
[[nodiscard]] std::optional<std::string> DroppedSamplesWarning(
    const FrameReport& report);

// The entry of `node` in `render_nodes` of the report's object. It holds
// every raw figure of the render node, device by device, and what the
// coordinator node measured. A lost render node's entry holds `lost: true` and
// what the coordinator node measured alone.
[[nodiscard]] base::bridge::json::Value RenderNodeOf(
    const RenderNodeFrame& node);

// The members of the object of `report` in the report file. The writer puts
// them after the schema's version and the run's identity:
//
// - the frame and its times;
// - the coordinator node's peak RSS and its machine, `system`;
// - the products;
// - the checkpoints written, `checkpoints`;
// - `render_nodes`;
// - `hints`, when the frame fires any.
[[nodiscard]] base::bridge::json::Object FrameLineOf(const FrameReport& report);

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
