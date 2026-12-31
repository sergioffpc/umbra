// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The report of a frame: what the coordinator node says of a frame once it is
// over (docs/adr/0023-phases-are-timed-and-reported.md). This file owns who
// measures what, when the report comes, and what it says.
//
// The problem. A user wants to know why a frame took as long as it did, and
// what to change. No process of the render knows that alone. Each render node
// knows its own machine and devices
// (include/umbra/network/protocol/render_node_figures.h). The coordinator node
// knows what reached it and what it wrote.
//
// The solution. Each render node sends its raw figures of the frame, and draws
// no conclusion. The coordinator node adds what it measured itself, and alone
// writes three things:
//
// - a summary, in the log;
// - an object with every figure, for programs to read, which goes into the file
//   `stats.<frame>.json`;
// - hints, each of which names a setting that slowed the frame down, and what
//   to change (include/umbra/shared/metric/hints.h).
//
// When the report comes. A frame is over once its products are written, and
// every render node that rendered it has sent its figures. A render node sends
// them when the next frame is announced, or when the run ends. So the report of
// frame N comes while frame N+1 renders:
//
//   passes of N folded ─┬─ write N ───────────────────┐
//                       │                             ├─▶ report of N
//                       └─ kFrame N+1 ─▶ kFigures N ──┘
//
// It comes once frame N+1 has rendered at the latest, with the figures that are
// there by then. After the last frame, the coordinator node waits at most 5 s
// for figures (kSilence, include/umbra/network/protocol/liveness.h).
//
// A render node that is lost sends no figures of the frame. Its part of the
// report is what the coordinator node measured on its side: the passes in its
// films, the bytes that it sent, its rate, the passes that came back, and why
// it was lost. A render node that leaves because it was asked to sends its
// figures as it leaves. One that leaves for a problem sends none.
//
// The summary. Its first line says how many passes the frame has, how many
// render nodes and devices rendered them, and how long that took. The lines
// below it say:
//
// - the slowest sync, and the slowest commit. The sync reads the frame from the
//   scene, and the commit copies it into the devices
//   (include/umbra/shared/metric/frame_statistics.h);
// - the largest peak RSS of a render node, which is the most memory that a
//   process held (include/umbra/shared/metric/peak_rss.h);
// - the coordinator node's own peak RSS;
// - the render nodes lost.
//
// The hints. Each rule looks at the figures of one thing:
//
//   about                       the hints
//   the coordinator node's      memory-limit, memory-stall, cpu-limit,
//   machine                     cpu-pressure, write-io, checkpoint-io
//   each render node's machine  memory-limit, memory-stall, cpu-limit,
//                               cpu-pressure, load-io
//   each device                 device-throttled
//   each connection             network-buffer, retransmissions,
//                               film-interval
//   the frame                   too-few-passes
//   the choice of devices       idle-gpu
//
// All that are about a render node need its figures, except film-interval. That
// one needs only what the coordinator node measured of its films
// (include/umbra/coordinator/run/film_interval.h).

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/bridge/openpgl/field.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/shared/film/product_film.h"
#include "umbra/shared/metric/frame_statistics.h"
#include "umbra/shared/metric/hints.h"
#include "umbra/shared/pass/learning.h"
#include "umbra/shared/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// For how long one device of a render node ran slowed down over a frame. The
// heartbeats of the render node say, about once per second, whether the device
// is slowed down right then (include/umbra/base/machine/live_devices.h). Each
// one that says so counts the time since the heartbeat before.
struct DeviceSlowdowns {
  // The device, by its name on its render node.
  std::string device;
  // The time slowed down by heat.
  shared::metric::PhaseTime thermal{};
  // The time slowed down by its power cap or a power brake.
  shared::metric::PhaseTime power{};
};

// What the coordinator node measured of one render node over one frame, on its
// own side of the connection.
struct NodeMeasures {
  // The passes folded from the render node's films of the frame, over every
  // product.
  base::quantity::PassTotal passes;
  // The render node's films of the frame that are folded.
  shared::film::PartialFilmCount films;
  // The bytes received from the render node over the frame, with the headers of
  // the messages. Most of them are films.
  base::quantity::Bytes received_bytes{0};
  // The render node's rate over the frame, in passes per second: the passes of
  // its films over the time that passed between them
  // (src/coordinator/run/frame_measures.h). None before a film gives one.
  std::optional<double> rate;
  // The passes that came back from the render node, to be rendered again: when
  // it was lost or left, or when a GPU of it failed.
  base::quantity::PassTotal passes_returned;
  // The mean film interval T of the zones that the render node got over the
  // frame (include/umbra/coordinator/run/film_interval.h). T is the target that
  // the coordinator node chose. A film goes earlier when a device runs out of
  // passes, so this does not say how often the films came. None when it got no
  // zone.
  std::optional<std::chrono::duration<double>> film_interval;
  // The mean cost of the render node's films over the frame: the time from when
  // the coordinator node let it send a film until the film was folded whole.
  // None when no film folded.
  std::optional<std::chrono::duration<double>> film_cost;
  // The part of film_cost that went into folding. The rest went into receiving.
  // None when no film folded.
  std::optional<std::chrono::duration<double>> folding_cost;
  // The render node's T when the rule asked for more than the longest T, with
  // the values it was chosen from. When that happened more than once over the
  // frame, it is the time when the rule asked for the most. None when it never
  // happened.
  std::optional<FilmInterval> film_interval_held;
  // The TCP segments, the pieces that TCP cuts what it sends into, sent to the
  // render node over the frame. The ones sent again count too. 0 over a
  // transport in memory.
  base::quantity::SegmentCount segments_sent;
  // The TCP segments sent again to the render node over the frame, since they
  // were lost on the way. 0 over a transport in memory.
  base::quantity::SegmentCount segments_retransmitted;
  // The largest size to which the coordinator node's kernel lets the receive
  // buffer of the connection grow. The buffer holds what has arrived and is not
  // read yet. None over a transport in memory.
  std::optional<base::quantity::Bytes> receive_buffer_ceiling;
  // The slowdowns of each device that can tell whether it is slowed down, in
  // the order in which they first told. A device that cannot tell has no entry.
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
  // How many devices had room in their memory for the frame, as the render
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
  // The pixels of the product's color that hold light
  // (include/umbra/coordinator/image/lit_pixels.h). 0 when the color is black.
  // None when the product has no color var.
  std::optional<base::quantity::PixelCount> lit_pixels;
  // The mean luminance of the product's color, a ratio to ACEScg's white
  // (include/umbra/coordinator/image/lit_pixels.h). None when the product has
  // no color var.
  std::optional<double> mean_luminance;
  // The product's samples per pixel.
  base::quantity::SampleCount samples_per_pixel;
  // The passes that its image holds. They are fewer than its samples per pixel
  // when the run stopped the frame at an earlier pass (RunRequest::to_pass).
  base::quantity::PassCount passes;
  // The partial films folded into the product film.
  shared::film::PartialFilmCount films;
  // The product's write.
  shared::metric::WriteStatistics write;
};

// How the bounces of a frame's paths were guided
// (include/umbra/shared/pass/learning.h), or why they were not.
enum class GuidingOutcome : std::uint8_t {
  // The learning phase trained a field, and the frame rendered with it.
  kGuided,
  // Path guiding is off in the stage: its render settings author
  // umbra:pathGuiding as false, or do not author it.
  kOffInScene,
  // The learning phase found no light: no sample of its paths carried any.
  kNoLight,
  // The run suspended or cancelled during the learning phase.
  kStopped,
};

// The learning phase of a frame. The figures other than `outcome` are those
// of the phase, and stay 0 for a frame that had none.
struct GuidingReport {
  // How the frame's paths were guided, or why they were not.
  GuidingOutcome outcome = GuidingOutcome::kOffInScene;
  // The learning phase's time: from the own render node's commit of the
  // frame until the field went to every render node. The frame's render
  // phase starts after it.
  shared::metric::PhaseTime learning{};
  // Of `learning`, the time the own render node traced, the time the
  // coordinator node trained, and the time it took to send the field to
  // every render node, each over every round.
  shared::metric::PhaseTime trace{};
  shared::metric::PhaseTime train{};
  shared::metric::PhaseTime send{};
  // The render node that traced: the coordinator node's own.
  base::identity::RenderNodeId render_node = base::identity::kNoRenderNode;
  // The cameras traced through, the rounds, and the passes of a small image
  // traced over every round and camera.
  base::quantity::ProductCount cameras;
  shared::pass::RoundCount rounds;
  base::quantity::PassCount passes;
  // The pixels of each camera's small image, its data window, in the order
  // of the cameras.
  std::vector<shared::product::PixelWindow> images;
  // The light samples that the coordinator node trained the field on, over
  // every round.
  shared::pass::LightSampleCount samples;
  // The regions of the field, and its size.
  base::bridge::openpgl::RegionCount regions;
  base::quantity::Bytes field_bytes;
  // The render nodes the field went to as the phase ended. One that joined
  // later got it too, and is not counted.
  base::quantity::RenderNodeCount sent_to;
};

// A frame of a distributed render, once it is over.
struct FrameReport {
  // The frame's number in the run.
  base::quantity::FrameIndex frame;
  // The frame's time code. None for the default time.
  std::optional<base::quantity::TimeCode> time_code;
  // The time of the frame's render. It runs from the first kCommitted of the
  // frame to reach the coordinator node, from any render node, until every pass
  // is folded. What comes before the commit, such as the start of a render
  // node, counts only in `time`. It is 0 when no render node committed the
  // frame.
  shared::metric::PhaseTime render{};
  // The frame's learning phase, which comes before its render phase.
  GuidingReport guiding;
  // The frame's whole time on the coordinator node, from its announcement to
  // the end of its last write.
  shared::metric::PhaseTime time{};
  // When the frame ended, from the start of the run.
  shared::metric::PhaseTime end{};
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
  std::vector<shared::metric::CheckpointWriteStatistics> checkpoints;
  // The file system of the checkpoint's file. A local disk for a run that
  // writes no checkpoint.
  base::machine::FileSystem checkpoint_file_system;
  // The number of frames in the run, for the remedy of the film-interval hint.
  base::quantity::FrameCount run_frames{1};
  // The usable GPUs that the run left idle, for the idle-gpu hint. See
  // RunRequest::idle_gpus in include/umbra/coordinator/run/coordinator_node.h.
  std::vector<std::string> idle_gpus;
  // The hints of the frame, as ReportHints gives them.
  std::vector<shared::metric::Hint> hints;
};

// The hints that `report` gives, in this order:
//
// 1. those about the coordinator node;
// 2. those about each render node, its devices and its connection, in the order
//    in which the render nodes joined;
// 3. too-few-passes.
[[nodiscard]] std::vector<shared::metric::Hint> ReportHints(
    const FrameReport& report);

// The summary of `report`: its first line, and the indented lines below it. See
// the file description.
[[nodiscard]] std::string SummaryLine(const FrameReport& report);

// The warning about the samples of `report` that were dropped: how many, and
// which device dropped the most. Empty when none was. A device drops a sample
// whose light is no finite number, since one such sample would spoil the mean
// of its pixel. The cause is a fault in a shader or in the scene. No setting of
// the run mends it, so this is a warning, and not a hint:
//
//   Frame 1001: 37 samples dropped as NaN or infinite (most on render node 2
//   (render-02) cpu1)
[[nodiscard]] std::optional<std::string> DroppedSamplesWarning(
    const FrameReport& report);

// The entry of `node` in `render_nodes` of the report's object. It holds what
// the coordinator node measured of the render node, and then every figure that
// the render node sent, device by device. The entry of a lost render node holds
// `lost: true` and the reason instead of figures.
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
