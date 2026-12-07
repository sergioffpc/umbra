// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the coordinator says of each frame of a distributed render, once it
// is over: its summary line, its object of the report
// (`stats.<frame>.json`) and its hints. The coordinator alone writes them, from
// what it measured itself, the films it folded and the products it wrote, and
// from each render node's own figures (kFigures,
// include/umbra/remote/render_node_figures.h)
// (docs/adr/0023-phases-are-timed-and-reported.md).
//
// A frame is over once its products are written and every render node that
// rendered it has sent its figures of it, which it does as the next frame
// is announced, or the run ends: so a frame's report comes while the next
// frame renders. A render node lost before it sent them has none: its part
// of the frame is what the coordinator measured of it alone, the passes
// folded from its films, the bytes it sent, its rate, the passes that
// returned as it went, and why. One that left cleanly sent them with its
// leave.
//
//   frame N   ──── folds ───┐ kFrame N+1
//   write N                 └─ denoise, write ─┐
//   figures of N            ◄── kFigures ──    ├─► the report of N:
//                                              ┘   summary, file, hints
//
// The summary line (info) names the render nodes and devices that rendered
// the frame and its passes, the slowest sync and commit with their render
// node, the largest peak RSS of a render node and the coordinator's own,
// and the render nodes lost. The hints (include/umbra/render/hints.h) are
// evaluated once for the coordinator, on its own figures: memory-limit,
// cpu-limit and write-io; once per render node, on its figures and system:
// memory-limit, cpu-limit and load-io; once per render node's connection:
// network-buffer, retransmissions and film-interval, the last from what
// the coordinator measured of its films alone
// (include/umbra/coordinator/film_interval.h); and once for the frame:
// too-few-passes.

#ifndef UMBRA_COORDINATOR_FRAME_REPORT_H_
#define UMBRA_COORDINATOR_FRAME_REPORT_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "umbra/coordinator/film_interval.h"
#include "umbra/core/safety.h"
#include "umbra/core/system_figures.h"
#include "umbra/ext/json/json.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/hints.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// What the coordinator measured of one render node over one frame, from
// its side of the connection.
struct NodeMeasures {
  // The passes folded from its films of the frame, and those films.
  std::uint64_t passes = 0;
  std::uint64_t films = 0;
  // The bytes received from it over the frame, its films mostly, the
  // frames' headers included.
  std::uint64_t received_bytes = 0;
  // Its rate over the frame, in passes per second: the passes of its films
  // folded over the times they measured (include/umbra/coordinator/
  // coordinator.h); none before a film measured one.
  std::optional<double> rate;
  // The passes it held that returned as it went, to be rendered again.
  std::uint64_t passes_returned = 0;
  // Its film interval T, in seconds: the mean of the T of the blocks
  // handed to it over the frame; none when it was handed none.
  std::optional<double> film_interval_seconds;
  // The mean cost of its films folded over the frame, in seconds, from the
  // coordinator's grant to their fold whole, and of that, the time folding
  // them; none when none folded.
  std::optional<double> film_seconds;
  std::optional<double> film_fold_seconds;
  // Its T, with what it was chosen from, when the longest T prevailed over
  // the budget for a block handed to it over the frame, the one of those
  // whose budget asked for the longest; none when it never did.
  std::optional<FilmInterval> film_interval_held;
  // The TCP segments sent to it over the frame, those sent again included,
  // and those sent again; 0 over a transport in memory.
  std::uint64_t segments_sent = 0;
  std::uint64_t segments_retransmitted = 0;
  // The largest the coordinator's kernel lets its connection's receive
  // buffer grow; none over a transport in memory.
  std::optional<std::uint64_t> receive_buffer_ceiling;
};

// One render node's part of a frame.
struct RenderNodeFrame {
  // Its number in the run, its host and devices, as it joined.
  std::uint32_t number = 0;
  std::string host;
  std::vector<remote::NodeDevice> devices;
  // The devices the frame's render data fit, as its kCommitted said; none
  // when it did not commit the frame.
  std::optional<std::uint32_t> fit;
  // What the coordinator measured of it.
  NodeMeasures measures;
  // Its own figures of the frame, as it sent them; none when it was lost
  // before it could, or sent none.
  std::optional<remote::RenderNodeFigures> figures;
  // Whether it was lost during the frame, its connection closed or silent,
  // rather than leaving.
  enum class Lost : std::uint8_t { kNo, kYes };
  Lost lost = Lost::kNo;
  // Why it took no part in the rest of the run, lost or left; empty when it
  // stayed.
  std::string gone;

  // How the coordinator's lines name it: "render node 2 (render-02)".
  [[nodiscard]] std::string Name() const;
};

// One product of a frame, as the coordinator folded and wrote it.
struct ProductReport {
  // Its file, as its lines name it.
  std::string file;
  // The pixels of its data window, its samples per pixel, and the partial
  // films folded into its film.
  std::uint64_t pixels = 0;
  std::uint64_t samples_per_pixel = 0;
  std::uint64_t films = 0;
  // Its denoise, when it has a denoised var, and its write.
  std::optional<render::DenoiseStatistics> denoise;
  render::WriteStatistics write;
};

// A frame of a distributed render, once it is over.
struct FrameReport {
  // Its number in the run, and its time code; none for the default time.
  std::uint32_t frame = 0;
  std::optional<double> time_code;
  // Its render, from its announcement to its last film folded.
  render::PhaseTime render{};
  // Its whole time on the coordinator, from its announcement to the end of
  // its last write, and when it ended, from the start of the run.
  render::PhaseTime time{};
  render::PhaseTime end{};
  // Its products, in the RenderSettings' order.
  std::vector<ProductReport> products;
  // The render nodes that took part in it, in the order they joined.
  std::vector<RenderNodeFrame> render_nodes;
  // The coordinator's peak RSS, read as the frame's report is made, and its
  // machine's state over the frame.
  std::uint64_t peak_rss_bytes = 0;
  core::SystemFigures system;
  // The network file system of each product's file, in their order; empty
  // for one on a local one.
  std::vector<std::string> product_file_systems;
  // The frames of the run, which the film-interval hint's remedy reads.
  std::uint64_t run_frames = 1;
  // The hints its figures fire, as ReportHints gives them.
  std::vector<render::Hint> hints;
};

// The hints `report` fires, in the order of the file's description: the
// coordinator's, then each render node's and its connection's, in the
// order they joined, then too-few-passes.
[[nodiscard]] std::vector<render::Hint> ReportHints(const FrameReport& report);

// The summary line of `report`: see the file's description.
[[nodiscard]] std::string SummaryLine(const FrameReport& report);

// The entry of `node` in `render_nodes` of the report's object: its every
// raw figure, device by device, and what the coordinator measured; for one
// lost, `lost: true` and what the coordinator measured alone.
[[nodiscard]] ext::json::Value RenderNodeOf(const RenderNodeFrame& node);

// The members of `report`'s object in the report, which its writer puts
// after the schema's version and the run's identity: the frame, its times,
// the coordinator's peak RSS, the products, `render_nodes`, and `hints`
// when it fired any.
[[nodiscard]] ext::json::Object FrameLineOf(const FrameReport& report);

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_FRAME_REPORT_H_
