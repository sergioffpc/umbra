// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra stats --compare` lays out the comparison of two runs. What a
// comparison is, and what it marks, is in apps/umbra/stats_compare.h.
//
// 1. Pair the frames of the two runs by their names. Runs that share no frame
//    are an error.
// 2. Read the figures of each frame from its report: its time, its phases, its
//    rays and its IO.
// 3. Write the figures, the new value first:
//    a. For one pair, write its phases. Then read each device's rate, wait and
//       rays, add them up by the device's name, and write them.
//    b. For several pairs, add up the figures of each run, and write the
//       totals. Then write one line per pair.
// 4. Name the frames that one run alone holds.
//
// The JSON takes steps 1 and 2, and always holds both the totals and the pairs.

#include "stats_compare.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "stats_fields.h"
#include "stats_files.h"
#include "stats_io.h"
#include "stats_marks.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.

namespace umbra::stats {
namespace {

using ::umbra::base::bridge::json::Array;
using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;

// The share of a change beyond which a phase is marked: 5%.
constexpr base::quantity::Fraction kMarkedShare(0.05F);

// The time that a phase must take in either run, per frame, to be marked.
constexpr Seconds kMarkedTime{1.0};

// The figures of one frame that a comparison shows, or their totals over
// several frames.
struct FrameFigures {
  // The frame's whole time.
  Seconds whole{};
  // The render's time.
  Seconds render{};
  // The products' denoise and write.
  ProductTimes products;
  // The time of the frame's sync on the render node that took longest.
  Seconds sync{};
  // The time of the frame's commit on the render node that took longest.
  Seconds commit{};
  // The coordinator node's peak memory; over several frames, the largest.
  std::optional<base::quantity::Bytes> peak_rss_bytes;
  // The IO of the frame's loads, writes and films.
  FrameIo io;
  // The rays of the frame's devices, over its render time. Empty when no
  // device holds rays.
  std::optional<Rays> rays;
};

// The rays that a line shows.
struct RayFigures {
  // The rays of every kind.
  std::uint64_t total = 0;
  // The samples they were traced for.
  std::uint64_t samples = 0;
  // The rays per second.
  double rate = 0.0;

  // Adds the rays of a device that traced at the same time. Each rate is over
  // its own device's busy time, so the sum is what the devices trace together
  // in a second. Rays::operator+= adds the times too. That suits frames, which
  // render one after another. For devices that trace together, it would give
  // the rate of an average device.
  RayFigures& operator+=(const RayFigures& other) {
    total += other.total;
    samples += other.samples;
    rate += other.rate;
    return *this;
  }
};

// One device's figures over a frame, summed over the render nodes that
// hold a device of its name.
struct DeviceFigures {
  // The device's name, such as "cpu0".
  std::string name;
  // Its passes per second, over a time that includes its waits.
  double rate = 0.0;
  // Its time waiting for passes.
  Seconds waiting{};
  // Whether that time is marked: the wait of one of the devices is.
  Attention waiting_attention = Attention::kNormal;
  // Its rays, with the rate over its busy time. Empty when it holds none.
  std::optional<RayFigures> rays;
};

// The figures of the frame that `report` reports.
FrameFigures FiguresOf(const Value& report) {
  FrameFigures figures{
      .whole = TimeOf(report, "seconds").value_or(Seconds()),
      .render = TimeOf(report, "render_seconds").value_or(Seconds()),
      .products = ProductTimesOf(report),
      .peak_rss_bytes = Size(report, "peak_rss_bytes"),
      .io = FrameIoOf(report),
      .rays = FrameRaysOf(report),
  };
  for (const Value& node : Elements(report, "render_nodes")) {
    if (const Value* const sync = Child(node, "sync")) {
      figures.sync =
          std::max(figures.sync, TimeOf(*sync, "seconds").value_or(Seconds()));
    }
    figures.commit = std::max(
        figures.commit, TimeOf(node, "commit_seconds").value_or(Seconds()));
  }
  return figures;
}

// The passes per second of `device`: its passes over the time it spent on its
// products, its waits for passes included. It is 0 when it spent no time.
double RateOf(const Value& device) {
  Seconds rendering{};
  for (const Value& product : Elements(device, "products")) {
    rendering += TimeOf(product, "seconds").value_or(Seconds());
  }
  const double passes = Number(device, "passes").value_or(0.0);
  // The passes and the seconds are both summed over the products.
  return rendering > Seconds::zero() ? passes / rendering.count() : 0.0;
}

// The figures of `rays`. The rate is 0 when they took no time.
RayFigures RayFiguresOf(const Rays& rays) {
  return {
      .total = rays.Total(),
      .samples = rays.samples,
      .rate = rays.time > Seconds::zero()
                  ? static_cast<double>(rays.Total()) / rays.time.count()
                  : 0.0,
  };
}

// The figures of `device` on one render node, in the frame that `report`
// reports.
DeviceFigures DeviceOf(const Value& device, const Value& report) {
  const std::optional<Seconds> waiting = TimeOf(device, "waiting_seconds");
  return {
      .name = std::string(Text(device, "name")),
      .rate = RateOf(device),
      .waiting = waiting.value_or(Seconds()),
      .waiting_attention = WaitingOf(waiting, TimeOf(report, "render_seconds")),
      .rays = DeviceRaysOf(device, Elements(report, "products"))
                  .transform(RayFiguresOf),
  };
}

// `sum` with `rays` added, or `sum` alone without them. `Figures` is Rays over
// frames, and RayFigures over devices.
template <typename Figures>
std::optional<Figures> Summed(std::optional<Figures> sum,
                              const std::optional<Figures>& rays) {
  if (rays.has_value()) {
    sum = sum.value_or(Figures()) += *rays;
  }
  return sum;
}

// The devices of every render node of the frame that `report` reports.
std::vector<DeviceFigures> EveryDeviceOf(const Value& report) {
  std::vector<DeviceFigures> devices;
  for (const Value& node : Elements(report, "render_nodes")) {
    for (const Value& device : Elements(node, "devices")) {
      devices.push_back(DeviceOf(device, report));
    }
  }
  return devices;
}

// The devices of the frame that `report` reports, by name, in the order
// they first appear. A name on several render nodes sums their figures.
std::vector<DeviceFigures> DevicesOf(const Value& report) {
  std::vector<DeviceFigures> devices;
  for (DeviceFigures& figures : EveryDeviceOf(report)) {
    const auto found =
        std::ranges::find(devices, figures.name, &DeviceFigures::name);
    if (found == devices.end()) {
      devices.push_back(std::move(figures));
      continue;
    }
    found->rate += figures.rate;
    found->waiting += figures.waiting;
    found->waiting_attention =
        Either(found->waiting_attention, figures.waiting_attention);
    found->rays = Summed(found->rays, figures.rays);
  }
  return devices;
}

// The change from `was` to `now`, as a whole percentage with its sign:
// "+10%", "−11%", or "0%". Empty when `was` is zero, since no percentage of
// zero gives `now`.
std::string Change(double now, double was) {
  if (was == 0.0) {
    return {};
  }
  // A change is signed, and may be several times the old value. So it is
  // no share of a whole, and it is written here.
  const double hundredths =
      std::round(base::quantity::kHundredths * (now - was) / was);
  if (hundredths > 0.0) {
    return std::format("+{:.0f}%", hundredths);
  }
  return hundredths < 0.0 ? std::format("−{:.0f}%", -hundredths) : "0%";
}

// "<now> (was <was>, <change>)". The change is left out when there is none,
// or when both values show alike: "0 ms (was 0 ms)".
std::string Was(std::string_view now, std::string_view was,
                std::string_view change) {
  return change.empty() || now == was
             ? std::format("{} (was {})", now, was)
             : std::format("{} (was {}, {})", now, was, change);
}

// Two times compared: "26.70 s (was 30.10 s, −11%)".
std::string DurationsCompared(Seconds now, Seconds was) {
  // The change is a ratio of the two times, whatever their unit.
  return Was(Duration(now), Duration(was), Change(now.count(), was.count()));
}

// A time of waiting, and whether it is marked.
struct Wait {
  // The time.
  Seconds time{};
  // Whether it deserves attention.
  Attention attention = Attention::kNormal;
};

// Two times of waiting compared, as DurationsCompared does, each with its own
// mark as `lines` draws it.
std::string WaitsCompared(const Lines& lines, const Wait& now,
                          const Wait& was) {
  const std::string now_text = Duration(now.time);
  const std::string was_text = Duration(was.time);
  // Was compares the two texts to leave out a change that does not show. The
  // marks would make equal texts differ, so that is decided here.
  return Was(lines.Mark(now_text, now.attention),
             lines.Mark(was_text, was.attention),
             now_text == was_text ? std::string()
                                  : Change(now.time.count(), was.time.count()));
}

// Two sizes compared: "1.1 GiB (was 1 GiB, +10%)".
std::string SizesCompared(base::quantity::Bytes now,
                          base::quantity::Bytes was) {
  return Was(std::format("{}", now), std::format("{}", was),
             Change(static_cast<double>(now.Value()),
                    static_cast<double>(was.Value())));
}

// Rays compared: their total, their rays per sample and their rays per second,
// each "<now> (was <was>, <change>)". A figure that either run cannot give is
// left out. There is no mark. More rays per sample mean longer paths, and
// fewer rays per second slower or fewer devices. A mark would not tell them
// apart.
std::string RaysCompared(const RayFigures& now, const RayFigures& was) {
  const auto per_sample = [](const RayFigures& rays) {
    return rays.samples > 0 ? static_cast<double>(rays.total) /
                                  static_cast<double>(rays.samples)
                            : 0.0;
  };
  const double now_per_sample = per_sample(now);
  const double was_per_sample = per_sample(was);
  return Joined({
      Was(base::diagnostic::FormatCount(now.total),
          base::diagnostic::FormatCount(was.total),
          Change(static_cast<double>(now.total),
                 static_cast<double>(was.total))),
      now_per_sample > 0.0 && was_per_sample > 0.0
          ? Was(std::format("{:.1f} per sample", now_per_sample),
                std::format("{:.1f}", was_per_sample),
                Change(now_per_sample, was_per_sample))
          : std::string(),
      now.rate > 0.0 && was.rate > 0.0
          ? Was(base::diagnostic::FormatRate(now.rate, "rays"),
                base::diagnostic::FormatRate(was.rate, "rays"),
                Change(now.rate, was.rate))
          : std::string(),
  });
}

// Whether a phase that took `was`, then `now`, is marked: its time changed by
// more than kMarkedShare of `was`, and is kMarkedTime or more in either run.
bool IsMarked(Seconds now, Seconds was) {
  return std::max(now, was) >= kMarkedTime && was > Seconds::zero() &&
         std::chrono::abs(now - was) > double{kMarkedShare.Value()} * was;
}

// A phase's time, compared, with its mark.
std::string PhaseText(Seconds now, Seconds was) {
  return DurationsCompared(now, was) + (IsMarked(now, was) ? " *" : "");
}

// Adds a warning when the two runs come from builds of different types. A Debug
// build renders many times slower than a Release one, so the change between
// them says nothing of the scene. There is none when a report lacks its type.
void AddBuildTypes(Lines& lines, const Value& base, const Value& current) {
  const std::string_view was = BuildTypeOf(base);
  const std::string_view now = BuildTypeOf(current);
  if (!was.empty() && !now.empty() && was != now) {
    lines.Add(1, "warning",
              std::format("the build types differ: the base is {}, and the new "
                          "run {}",
                          was, now));
  }
}

// Adds the runs' heading: the new run's scene, and each run's build. The
// base's scene follows its build, with a warning, when it differs. Another
// warning follows when the build types differ.
void AddRuns(Lines& lines, const Value& base, const Value& current) {
  const std::string scene = SceneOf(current);
  const std::string base_scene = SceneOf(base);
  lines.Add(0, std::format("Run: {}", scene));
  if (base_scene == scene) {
    lines.Add(1, "base", BuildOf(base));
    lines.Add(1, "new", BuildOf(current));
    AddBuildTypes(lines, base, current);
    return;
  }
  lines.Add(1, "base", std::format("{}, {}", BuildOf(base), base_scene));
  lines.Add(1, "new", BuildOf(current));
  lines.Add(1, "warning", "the base rendered another scene or other settings");
  AddBuildTypes(lines, base, current);
}

// Adds the peak memory of the coordinator node, compared, when both runs have
// it.
void AddPeakRss(Lines& lines, const FrameFigures& was,
                const FrameFigures& now) {
  if (!now.peak_rss_bytes.has_value() || !was.peak_rss_bytes.has_value()) {
    return;
  }
  lines.Add(1, "peak RSS",
            SizesCompared(*now.peak_rss_bytes, *was.peak_rss_bytes) +
                ", coordinator node");
}

// One IO figure, compared, or empty when either run lacks it or both
// hold zero.
std::string IoFigureText(const Lines& lines, const IoFigure& was,
                         const IoFigure& now) {
  if (now.bytes.has_value() && was.bytes.has_value() &&
      (*now.bytes > base::quantity::Bytes() ||
       *was.bytes > base::quantity::Bytes())) {
    return SizesCompared(*now.bytes, *was.bytes);
  }
  if (now.text_time.has_value() && was.text_time.has_value() &&
      (*now.text_time > Seconds::zero() || *was.text_time > Seconds::zero())) {
    return WaitsCompared(lines,
                         {.time = *now.text_time, .attention = now.attention},
                         {.time = *was.text_time, .attention = was.attention});
  }
  return {};
}

// Adds the IO figures of a frame or of the totals, compared.
void AddIo(Lines& lines, const FrameIo& was, const FrameIo& now) {
  const std::array<IoFigure, kIoFigures> before = IoFiguresOf(was);
  const std::array<IoFigure, kIoFigures> after = IoFiguresOf(now);
  for (std::size_t figure = 0; figure < kIoFigures; ++figure) {
    lines.Add(1, after.at(figure).label,
              IoFigureText(lines, before.at(figure), after.at(figure)));
  }
}

// Adds the phases of a frame, compared.
void AddPhases(Lines& lines, const FrameFigures& was, const FrameFigures& now) {
  lines.Add(1, "render", PhaseText(now.render, was.render));
  if (now.products.denoised > 0 || was.products.denoised > 0) {
    lines.Add(1, "denoise",
              PhaseText(now.products.denoise, was.products.denoise));
  }
  lines.Add(1, "write", PhaseText(now.products.write, was.products.write));
  lines.Add(1, "sync", PhaseText(now.sync, was.sync));
  lines.Add(1, "commit", PhaseText(now.commit, was.commit));
  AddPeakRss(lines, was, now);
  AddIo(lines, was.io, now.io);
}

// Adds the devices of `devices` that `others` lacks, each on a line that
// names the run that holds it.
void AddDevicesOnlyIn(Lines& lines, std::span<const DeviceFigures> devices,
                      std::span<const DeviceFigures> others,
                      std::string_view run) {
  for (const DeviceFigures& device : devices) {
    if (!std::ranges::contains(others, device.name, &DeviceFigures::name)) {
      lines.Add(0, std::format("Device {}: only in {}", device.name, run));
    }
  }
}

// Adds the devices of a frame, compared, then those one run alone holds.
void AddDevices(Lines& lines, const Value& base, const Value& current) {
  const std::vector<DeviceFigures> was = DevicesOf(base);
  const std::vector<DeviceFigures> now = DevicesOf(current);
  for (const DeviceFigures& device : now) {
    const auto before =
        std::ranges::find(was, device.name, &DeviceFigures::name);
    if (before == was.end()) {
      continue;
    }
    lines.Add(0, std::format("Device {}", device.name));
    lines.Add(1, "rate",
              Was(base::diagnostic::FormatRate(device.rate, "passes"),
                  base::diagnostic::FormatRate(before->rate, "passes"),
                  Change(device.rate, before->rate)));
    if (device.rays.has_value() && before->rays.has_value()) {
      lines.Add(1, "rays", RaysCompared(*device.rays, *before->rays));
    }
    lines.Add(
        1, "waiting",
        WaitsCompared(
            lines,
            {.time = device.waiting, .attention = device.waiting_attention},
            {.time = before->waiting, .attention = before->waiting_attention}));
  }
  AddDevicesOnlyIn(lines, now, was, "the new run");
  AddDevicesOnlyIn(lines, was, now, "the base");
}

// Adds one frame that both runs hold, in detail.
void AddFrame(Lines& lines, const Value& base, const Value& current) {
  const FrameFigures was = FiguresOf(base);
  const FrameFigures now = FiguresOf(current);
  lines.Add(0, std::format("Frame {}: {}", FrameName(current),
                           DurationsCompared(now.whole, was.whole)));
  AddPhases(lines, was, now);
  AddDevices(lines, base, current);
}

// One frame of both runs.
struct FramePair {
  // The frame's report in the base run.
  const Value* base;
  // The frame's report in the new run.
  const Value* current;
};

// The report of the frame of `frames` named `name`, or null.
const Value* UMBRA_NULLABLE Named(std::span<const FrameFile> frames,
                                  std::string_view name) {
  const auto found = std::ranges::find_if(frames, [&](const FrameFile& frame) {
    return FrameName(frame.report) == name;
  });
  return found == frames.end() ? nullptr : &found->report;
}

// The frames that both runs hold, matched by their names, in the new run's
// order.
std::vector<FramePair> PairsOf(std::span<const FrameFile> base,
                               std::span<const FrameFile> current) {
  std::vector<FramePair> pairs;
  for (const FrameFile& frame : current) {
    if (const Value* const was = Named(base, FrameName(frame.report))) {
      pairs.push_back({.base = was, .current = &frame.report});
    }
  }
  return pairs;
}

// The reports of the frames of `frames` that `other` lacks.
std::vector<const Value*> FramesOnlyIn(std::span<const FrameFile> frames,
                                       std::span<const FrameFile> other) {
  std::vector<const Value*> only;
  for (const FrameFile& frame : frames) {
    if (Named(other, FrameName(frame.report)) == nullptr) {
      only.push_back(&frame.report);
    }
  }
  return only;
}

// Whether the frame of `next` follows the frame of `report`: both have a time
// code, the first is a whole number, and the second is one more.
bool IsNextFrame(const Value& report, const Value& next) {
  const std::optional<double> frame = Number(report, "frame");
  const std::optional<double> following = Number(next, "frame");
  return frame.has_value() && following.has_value() &&
         *frame == std::floor(*frame) && *following == *frame + 1.0;
}

// `reports` split into runs of frames that follow each other, in order.
std::vector<std::vector<const Value*>> ConsecutiveRuns(
    std::span<const Value* const> reports) {
  std::vector<std::vector<const Value*>> runs;
  for (const Value* const report : reports) {
    if (runs.empty() || !IsNextFrame(*runs.back().back(), *report)) {
      runs.emplace_back();
    }
    runs.back().push_back(report);
  }
  return runs;
}

// The names of the frames of `reports`, in order. Three or more that follow
// each other make a range: "5, 25 to 28".
std::string FrameList(std::span<const Value* const> reports) {
  std::vector<std::string> names;
  for (const std::vector<const Value*>& run : ConsecutiveRuns(reports)) {
    if (run.size() >= 3) {
      names.push_back(std::format("{} to {}", FrameName(*run.front()),
                                  FrameName(*run.back())));
      continue;
    }
    for (const Value* const report : run) {
      names.push_back(FrameName(*report));
    }
  }
  std::string list;
  for (const std::string& name : names) {
    list += list.empty() ? name : ", " + name;
  }
  return list;
}

// The names of the frames of `frames` that `other` lacks, as "frame 3" or
// "frames 5, 25 to 28". Empty when there is none.
std::string OnlyIn(std::span<const FrameFile> frames,
                   std::span<const FrameFile> other) {
  const std::vector<const Value*> only = FramesOnlyIn(frames, other);
  return only.empty()
             ? std::string()
             : std::format("{} {}", only.size() == 1 ? "frame" : "frames",
                           FrameList(only));
}

// The figures of the frames that both runs hold, summed, for each run.
struct PairTotals {
  // The base run's figures, summed.
  FrameFigures was;
  // The new run's figures, summed.
  FrameFigures now;
  // The frame the new run took longest on.
  const FramePair* UMBRA_NULLABLE slowest = nullptr;
};

// Adds `frame`'s figures to `sum`. The peak memory keeps the largest.
void Accumulate(FrameFigures& sum, const FrameFigures& frame) {
  sum.whole += frame.whole;
  sum.render += frame.render;
  sum.products.denoise += frame.products.denoise;
  sum.products.denoised += frame.products.denoised;
  sum.products.write += frame.products.write;
  sum.sync += frame.sync;
  sum.commit += frame.commit;
  if (frame.peak_rss_bytes.has_value()) {
    sum.peak_rss_bytes =
        std::max(sum.peak_rss_bytes.value_or(base::quantity::Bytes()),
                 *frame.peak_rss_bytes);
  }
  Accumulate(sum.io, frame.io);
  sum.rays = Summed(sum.rays, frame.rays);
}

// The totals of `pairs`.
PairTotals TotalsOf(std::span<const FramePair> pairs) {
  PairTotals totals;
  Seconds slowest(-1.0);
  for (const FramePair& pair : pairs) {
    const FrameFigures now = FiguresOf(*pair.current);
    Accumulate(totals.was, FiguresOf(*pair.base));
    Accumulate(totals.now, now);
    if (now.whole > slowest) {
      slowest = now.whole;
      totals.slowest = &pair;
    }
  }
  return totals;
}

// A phase's total time over `frames` frames, compared, with its mean time per
// frame. The mean decides the mark, so a phase has the same limit of a second
// here as in the comparison of one frame.
std::string TotalText(Seconds now, Seconds was, std::size_t frames) {
  const double count = static_cast<double>(std::max<std::size_t>(frames, 1));
  return std::format("{}, {} per frame (was {}){}", DurationsCompared(now, was),
                     Duration(now / count), Duration(was / count),
                     IsMarked(now / count, was / count) ? " *" : "");
}

// Adds the phases of the frames that both runs hold, summed.
void AddTotalPhases(Lines& lines, const PairTotals& totals,
                    std::size_t frames) {
  const FrameFigures& now = totals.now;
  const FrameFigures& was = totals.was;
  lines.Add(1, "render", TotalText(now.render, was.render, frames));
  if (now.products.denoised > 0 || was.products.denoised > 0) {
    lines.Add(1, "denoise",
              TotalText(now.products.denoise, was.products.denoise, frames));
  }
  lines.Add(1, "write",
            TotalText(now.products.write, was.products.write, frames));
  lines.Add(1, "sync", TotalText(now.sync, was.sync, frames));
  lines.Add(1, "commit", TotalText(now.commit, was.commit, frames));
  if (now.rays.has_value() && was.rays.has_value()) {
    lines.Add(1, "rays",
              RaysCompared(RayFiguresOf(*now.rays), RayFiguresOf(*was.rays)));
  }
}

// Adds the totals of the frames that both runs hold, their slowest, and
// the largest peak memory.
void AddTotals(Lines& lines, std::span<const FramePair> pairs) {
  const PairTotals totals = TotalsOf(pairs);
  lines.Add(0, std::format("Frames {} to {}: {} in both",
                           FrameName(*pairs.front().current),
                           FrameName(*pairs.back().current),
                           Counted(pairs.size(), "frame", "frames")));
  AddTotalPhases(lines, totals, pairs.size());
  if (totals.slowest != nullptr) {
    const FramePair& slowest = *totals.slowest;
    lines.Add(1, "slowest frame",
              std::format("{}, {}", FrameName(*slowest.current),
                          DurationsCompared(FiguresOf(*slowest.current).whole,
                                            FiguresOf(*slowest.base).whole)));
  }
  AddPeakRss(lines, totals.was, totals.now);
  AddIo(lines, totals.was.io, totals.now.io);
}

// Adds the totals of `pairs`, then a line per frame.
void AddFrames(Lines& lines, std::span<const FramePair> pairs) {
  AddTotals(lines, pairs);
  for (const FramePair& pair : pairs) {
    lines.Add(0, std::format("Frame {}: {}", FrameName(*pair.current),
                             DurationsCompared(FiguresOf(*pair.current).whole,
                                               FiguresOf(*pair.base).whole)));
  }
}

// The time code of the frame that `report` reports, as its report gives
// it: a number, or null for the default time.
Value TimeCodeOf(const Value& report) {
  const Value* const frame = base::bridge::json::Find(report, "frame");
  return frame == nullptr ? Value() : *frame;
}

// `bytes` as JSON: a number, or null without it.
Value BytesJson(std::optional<base::quantity::Bytes> bytes) {
  return bytes.has_value() ? Value(*bytes) : Value();
}

// The figures of one frame, or their totals, as JSON. The IO figures
// follow, those the frames hold.
Object FiguresJson(const FrameFigures& figures) {
  Object members{
      {.name = "seconds", .value = figures.whole.count()},
      {.name = "render_seconds", .value = figures.render.count()},
      {.name = "denoise_seconds", .value = figures.products.denoise.count()},
      {.name = "write_seconds", .value = figures.products.write.count()},
      {.name = "sync_seconds", .value = figures.sync.count()},
      {.name = "commit_seconds", .value = figures.commit.count()},
      {.name = "peak_rss_bytes", .value = BytesJson(figures.peak_rss_bytes)},
  };
  if (figures.rays.has_value()) {
    members.push_back({.name = "rays_camera", .value = figures.rays->camera});
    members.push_back({.name = "rays_bounce", .value = figures.rays->bounce});
    members.push_back({.name = "rays_shadow", .value = figures.rays->shadow});
  }
  for (base::bridge::json::Member& member : IoMembers(figures.io)) {
    members.push_back(std::move(member));
  }
  return members;
}

// The identity and the totals of one run over `frames` frames, as JSON.
// `report` is one of the run's reports, which names the run.
Value TotalsJson(const Value& report, const FrameFigures& sum,
                 std::size_t frames) {
  const Value* const run = Child(report, "run");
  Object members{
      {.name = "run", .value = run == nullptr ? Value() : *run},
      {.name = "frames", .value = frames},
  };
  for (base::bridge::json::Member& member : FiguresJson(sum)) {
    members.push_back(std::move(member));
  }
  return members;
}

// The pair of one frame, as JSON.
Value PairJson(const FramePair& pair) {
  return Object{
      {.name = "frame", .value = TimeCodeOf(*pair.current)},
      {.name = "base", .value = FiguresJson(FiguresOf(*pair.base))},
      {.name = "new", .value = FiguresJson(FiguresOf(*pair.current))},
  };
}

// The time codes of the frames of `frames` that `other` lacks, as JSON.
Value OnlyInJson(std::span<const FrameFile> frames,
                 std::span<const FrameFile> other) {
  Array codes;
  for (const Value* const report : FramesOnlyIn(frames, other)) {
    codes.push_back(TimeCodeOf(*report));
  }
  return codes;
}

// The error for runs that share no frame, naming each run's frames.
base::core::Error NoFrameShared(std::span<const FrameFile> base,
                                std::span<const FrameFile> current) {
  return {base::core::ErrorCode::kInvalidArgument,
          std::format("stats: the runs share no frame; the base has {}, and "
                      "this run has {}",
                      OnlyIn(base, current), OnlyIn(current, base))};
}

}  // namespace

std::expected<std::string, base::core::Error> CompareText(
    std::span<const FrameFile> base, std::span<const FrameFile> current,
    MarkStyle marks) {
  const std::vector<FramePair> pairs = PairsOf(base, current);
  if (pairs.empty()) {
    return std::unexpected(NoFrameShared(base, current));
  }
  Lines lines(marks);
  AddRuns(lines, *pairs.front().base, *pairs.front().current);
  if (pairs.size() == 1) {
    AddFrame(lines, *pairs.front().base, *pairs.front().current);
  } else {
    AddFrames(lines, pairs);
  }
  lines.Add(0, "Only in the base", OnlyIn(base, current));
  lines.Add(0, "Only in the new run", OnlyIn(current, base));
  return lines.Take();
}

std::expected<Value, base::core::Error> ComparedReport(
    std::span<const FrameFile> base, std::span<const FrameFile> current) {
  const std::vector<FramePair> pairs = PairsOf(base, current);
  if (pairs.empty()) {
    return std::unexpected(NoFrameShared(base, current));
  }
  const PairTotals totals = TotalsOf(pairs);
  Array frames;
  for (const FramePair& pair : pairs) {
    frames.push_back(PairJson(pair));
  }
  return Object{
      {
          .name = "base",
          .value = TotalsJson(*pairs.front().base, totals.was, pairs.size()),
      },
      {
          .name = "new",
          .value = TotalsJson(*pairs.front().current, totals.now, pairs.size()),
      },
      {.name = "frames", .value = std::move(frames)},
      {.name = "only_in_base", .value = OnlyInJson(base, current)},
      {.name = "only_in_new", .value = OnlyInJson(current, base)},
  };
}

}  // namespace umbra::stats
