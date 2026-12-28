// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The three rules about devices, device-throttled, gpu-compile and idle-gpu.
// include/umbra/contract/metric/hints.h explains the hints.
//
// 1. device-throttled. A processor that is too hot, or draws too much power,
//    slows itself down (include/umbra/base/machine/live_devices.h). Each
//    heartbeat, a short message that a render node sends at a regular interval,
//    says whether each device is slowed down, and why. The coordinator node
//    adds up the time between the heartbeats that said so, by reason. The hint
//    names the reason of the longer time, since the remedies differ: better
//    cooling for heat, and a higher limit for power.
//
// 2. gpu-compile. OptiX compiles umbra's programs for a GPU and its driver
//    before the GPU first renders, and keeps the result in its disk cache. A
//    run that finds it there skips the compile, which takes seconds. A render
//    node that compiled says how long its devices took. The rule fires
//    whenever one did, however long, since the remedy saves all of it: a cache
//    that outlives the run, as a container keeps it only when it mounts it.
//
// 3. idle-gpu. A run renders on one kind of device
//    (include/umbra/contract/metric/device_kind.h), and on CPUs unless its user
//    asks for GPUs. So a user who has a GPU may not know that it stood still.
//    The rule fires when a run on CPU devices left a usable GPU of the
//    coordinator node's machine idle. It reads no time, since the answer is the
//    same for a short frame and a long one. umbra does not say which kind would
//    be faster: it has not rendered the scene on the GPU. The remedy gives the
//    option to try.

#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "hint_figures.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/identity/network.h"  // IWYU pragma: keep, for the formatter.
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"

namespace umbra::contract::metric {
namespace {

using ::umbra::base::quantity::Fraction;

// The share of a device's render from which its slowdown is a hint.
constexpr Fraction kSlowedShare(0.1F);

}  // namespace

std::optional<Hint> DeviceThrottledHint(const DeviceThrottle& throttle) {
  const PhaseTime slowed = throttle.thermal + throttle.power;
  if (throttle.rendering < kShortestPhase ||
      ShareOf(slowed, throttle.rendering) < kSlowedShare) {
    return std::nullopt;
  }
  const std::string_view reason =
      ThrottleReasonOf(throttle.thermal, throttle.power);
  const bool power = reason == "power";
  return Hint{
      .rule = "device-throttled",
      .render_node = throttle.render_node,
      .device = throttle.device,
      .figures =
          {
              SecondsFigure("throttled_seconds", slowed),
              SecondsFigure("thermal_seconds", throttle.thermal),
              SecondsFigure("power_seconds", throttle.power),
              SecondsFigure("render_seconds", throttle.rendering),
          },
      .finding = std::format(
          "{} of {} ran slowed down {} of its {} of render ({:.0}), most of it "
          "{}.",
          throttle.device, throttle.render_node,
          base::diagnostic::FormatDuration(slowed),
          base::diagnostic::FormatDuration(throttle.rendering),
          ShareOf(slowed, throttle.rendering),
          power ? "at its power cap" : "too hot"),
      .remedy = power ? "Check the GPU's power limit, and raise it up to its "
                        "maximum:\nnvidia-smi -q -d POWER\nnvidia-smi -pl "
                        "<watts>"
                      : "Check the machine's cooling, and the device's "
                        "temperature:\nsensors\nnvidia-smi -q -d TEMPERATURE",
  };
}

std::string_view ThrottleReasonOf(PhaseTime thermal, PhaseTime power) {
  if (thermal + power <= PhaseTime{}) {
    return {};
  }
  return power > thermal ? "power" : "thermal";
}

std::optional<Hint> GpuCompileHint(const base::identity::HostName& render_node,
                                   std::optional<PhaseTime> compile) {
  if (!compile.has_value()) {
    return std::nullopt;
  }
  return Hint{
      .rule = "gpu-compile",
      .render_node = render_node,
      .device = {},
      .figures = {SecondsFigure("compile_seconds", *compile)},
      .finding =
          std::format("{} compiled its GPU programs, which took {}.",
                      render_node, base::diagnostic::FormatDuration(*compile)),
      .remedy =
          "A run that finds them in OptiX's cache skips this. Keep the "
          "cache's directory, OPTIX_CACHE_PATH, between runs.",
  };
}

std::optional<Hint> IdleGpuHint(std::span<const std::string> gpus) {
  if (gpus.empty()) {
    return std::nullopt;
  }
  std::string names;
  for (const std::string& gpu : gpus) {
    names += (names.empty() ? "" : ", ") + gpu;
  }
  return Hint{
      .rule = "idle-gpu",
      .render_node = {},
      .device = {},
      .figures = {CountFigure("idle_gpus", gpus.size())},
      .finding = std::format(
          "The run rendered on CPU devices, and left {} of this machine idle.",
          names),
      .remedy = "Render on the GPUs instead, in a new run:\n--devices=all,gpu",
  };
}

}  // namespace umbra::contract::metric
