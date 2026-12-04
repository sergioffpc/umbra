// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The cluster map: what each render node of a distributed render, and
// each device inside it, did over the whole run, logged at info once the
// run ends, after the last frame's summary line. It is read from the
// frames' reports alone (include/umbra/coordinator/frame_report.h), so
// that it says nothing the summaries and `stats.<frame>.json` do not.
//
//   Cluster map: 4,096 passes on 2 render nodes
//     render node 1 (render-01), 2 devices: 3,072 passes (75%), 102.4
//       passes/s; per frame sync 2.31 s, commit 312 ms; peak RSS 9.8 GiB,
//       3.2 GiB at most on a device; waiting 1.20 s (2%)
//       cpu0 (cpu): 1,024 passes (25% of the render, 33% of render node
//         1), 34.1 passes/s; waiting 1.20 s (4%)
//       gpu0 (gpu): 2,048 passes (50% of the render, 67% of render node
//         1), 68.3 passes/s; waiting 0 ms (0%)
//     render node 2 (render-02), 1 device: 1,024 passes (25%), ...; lost
//
// (each row one line). The percentages say which render nodes, and which
// devices inside each, rendered most of the render's passes: the render
// nodes' add up to 100%, and each render node's devices' to its own, as
// Hamilton's method rounds them (include/umbra/core/apportion.h). The
// rates say which are fastest, apart from how long each took part: the
// passes over the time it took part in the render, waits included.
//
// A render node's passes are those folded from its films, every frame's
// summed: what the coordinator measured, whose sum is the render's. Its
// devices' split is that of their figures: the passes each said it
// rendered, over every frame it sent figures of. A render node lost in
// the middle of a frame sent no figures of it, yet the passes of its films
// folded before count; its devices' split is that of the figures it sent
// before it was lost; one lost before it sent any has no split, and its
// devices' rows say so ("no figures of its passes"). The figures and the
// films count the same passes otherwise, so that the split is exact for a
// render node never lost.
//
// A device's time in the render is its time on each product of each
// frame, from its first batch to its film handed over, plus its waits
// after its last product: its time waiting for work
// (include/umbra/remote/render_node_figures.h) is a part of it. A render
// node's is, frame by frame, that of its device longest in the frame, or,
// for a frame it sent no figures of, lost in it, the frame's render, from
// its announcement to its last film folded. A render node's row sums its
// devices' waits, and their times.

#ifndef UMBRA_COORDINATOR_CLUSTER_MAP_H_
#define UMBRA_COORDINATOR_CLUSTER_MAP_H_

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/coordinator/frame_report.h"
#include "umbra/core/safety.h"
#include "umbra/device/device.h"
#include "umbra/render/frame_statistics.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// One device of a render node over the run.
struct DeviceRow {
  // Its name on the render node ("cpu0"), and its kind, as the render
  // node's join gave them; none for a device its figures name alone.
  std::string name;
  std::optional<device::DeviceKind> kind;
  // Its share of the render node's passes, as its figures split them.
  std::uint64_t passes = 0;
  // Those passes as a whole percentage of the render's, and of the render
  // node's.
  std::uint64_t percent_of_render = 0;
  std::uint64_t percent_of_render_node = 0;
  // Its time in the render, and of it, its time waiting for work: see the
  // file's description.
  render::PhaseTime time{};
  render::PhaseTime waiting{};

  // Its passes per second of its time in the render; none before it took
  // part.
  [[nodiscard]] std::optional<double> Rate() const;
  // Its waits as a whole percentage of its time in the render.
  [[nodiscard]] std::uint64_t WaitingPercent() const;
};

// One render node over the run.
struct RenderNodeRow {
  // Its number in the run and its host, as the coordinator names it.
  std::uint32_t number = 0;
  std::string host;
  // The passes folded from its films, over every frame, and those as a
  // whole percentage of the render's.
  std::uint64_t passes = 0;
  std::uint64_t percent = 0;
  // Its time in the render: see the file's description.
  render::PhaseTime render{};
  // The frames it sent figures of, and, over those, its mean sync and
  // commit per frame; zero without any.
  std::uint32_t frames_with_figures = 0;
  render::PhaseTime sync{};
  render::PhaseTime commit{};
  // Its largest peak RSS, and the most memory one of its devices held
  // after a commit, as its figures say; 0 without any.
  std::uint64_t peak_rss_bytes = 0;
  std::uint64_t largest_held_bytes = 0;
  // The time code of each frame in which one of its devices sat out, the
  // frame's render data too large for it; none for the default time.
  std::vector<std::optional<double>> sat_out;
  // Whether it was lost, its connection closed or silent, rather than
  // leaving or staying to the end.
  enum class Lost : std::uint8_t { kNo, kYes };
  Lost lost = Lost::kNo;
  // Its devices, in the order its join gave them; their passes are 0 when
  // its figures named no pass of any.
  std::vector<DeviceRow> devices;

  // How the map names it: "render node 2 (render-02)".
  [[nodiscard]] std::string Name() const;
  // Its passes per second of its time in the render; none before it took
  // part.
  [[nodiscard]] std::optional<double> Rate() const;
  // Its devices' waits, summed.
  [[nodiscard]] render::PhaseTime Waiting() const;
  // Its devices' waits as a whole percentage of their times, summed.
  [[nodiscard]] std::uint64_t WaitingPercent() const;
};

// The cluster map of a run.
struct ClusterMap {
  // The render's passes: those folded from every render node's films.
  std::uint64_t passes = 0;
  // Every render node that took part in a frame, in the order each first
  // did.
  std::vector<RenderNodeRow> render_nodes;
};

// The cluster map of the run whose frames' reports are `frames`, in their
// order: see the file's description.
[[nodiscard]] ClusterMap ClusterMapOf(std::span<const FrameReport> frames);

// The lines of `map` as the coordinator logs them, each ending in a
// newline: a heading, then a row per render node, each of its devices'
// indented under it.
[[nodiscard]] std::string ClusterMapText(const ClusterMap& map);

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_CLUSTER_MAP_H_
