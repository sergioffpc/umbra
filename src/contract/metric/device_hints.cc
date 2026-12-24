// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The two rules about one device of a render node, device-throttled and
// device-share. This file owns what it means that a device pays for itself.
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
// 2. device-share. It finds a device that costs the render more than it adds.
//
//    What a device adds. The devices take the passes of a product from one
//    counter, and a faster device comes back for more sooner
//    (include/umbra/contract/pass/pass_counter.h). So the number of passes that
//    each one rendered shows its speed.
//
//    What a device costs. It takes something from the others. A host thread
//    drives it, and the threads of a CPU device take cores. Its film is one
//    more to merge. So the fastest device renders a little slower beside it.
//
//    When it pays. A device pays for itself when it renders more passes than
//    the fastest device loses. Say a GPU alone renders 1,000 passes in some
//    time. Beside a slow CPU device, it loses 5% of its speed, and renders 950
//    in the same time:
//
//      GPU alone          1,000 passes
//      GPU and CPU          950 passes  +  the CPU's passes
//
//    The CPU pays for itself if it renders more than the 50 passes lost. That
//    is 50 / 950, about 5.3%, of what the GPU rendered. In general, the slow
//    device renders p passes. The fastest device renders P, and is slowed by a
//    share δ. The slow device pays when
//
//      p / P > δ / (1 − δ)
//
//    The threshold. One run cannot show δ, because it does not render the frame
//    twice. So the threshold is a constant, kPaidRatio. A benchmark measured δ,
//    as the GPU's rate beside the CPU against its rate alone (the combined case
//    of BM_Render, benchmarks/device/pipeline/render_throughput.h). kPaidRatio
//    is the middle of the δ / (1 − δ) that it gave. A device near it is about
//    even: leaving it out changes the render node's speed by a few percent
//    either way. A device far under it costs more than it renders.
//
//    Why against the fastest. Each device is compared with the fastest one, and
//    not with the total. Of 24 equal GPUs, each renders only 4.2% of the
//    passes, and each pays.
//
//    Too few passes to tell. The fastest device must have rendered
//    kFewestPasses. With fewer, a device with no pass may have found none left
//    to take, and nothing says that it is slow.
//
//    The remedy lists the devices that pay, for --devices. umbra never leaves a
//    device out on its own
//    (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hint_figures.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity_format.h"  // IWYU pragma: keep, for the formatters.
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"

namespace umbra::contract::metric {
namespace {

using ::umbra::base::quantity::Fraction;
using ::umbra::base::quantity::PassTotal;

// The share of a device's render from which its slowdown is a hint.
constexpr Fraction kSlowedShare(0.1F);

// The ratio of a device's passes to the fastest device's below which it
// does not pay for what it costs the other devices. The combined case of
// BM_Render measured δ / (1 − δ) at 3.5% to 6.5%, with a CPU of 64 threads
// beside one GPU. The cases are the plane and the cloud at 1080p and 256 passes
// (benchmarks/device/pipeline/render_throughput.h).
constexpr Fraction kPaidRatio(0.05F);

// The fewest passes of the fastest device from which the rule tells a
// device's ratio: 1 / kPaidRatio. With fewer, one pass is more than
// kPaidRatio of them.
constexpr PassTotal kFewestPasses(20);

// The passes a render node's devices rendered of a frame, and its fastest
// device: the one of the most passes.
struct NodePasses {
  // Every device's passes, summed.
  PassTotal total;
  // The fastest device. Null when the render node has no device.
  const DevicePasses* UMBRA_NULLABLE fastest = nullptr;
};

// Returns the passes of the devices of `shares`, and the fastest of them.
NodePasses PassesOf(const DeviceShares& shares) {
  NodePasses passes;
  for (const DevicePasses& device : shares.devices) {
    passes.total += device.passes;
    if (passes.fastest == nullptr || device.passes > passes.fastest->passes) {
      passes.fastest = &device;
    }
  }
  return passes;
}

// Whether `device` rendered too few passes beside `fastest` to pay for
// itself.
bool IsTooFew(const DevicePasses& device, const DevicePasses& fastest) {
  return base::quantity::ShareOf(device.passes.Value(),
                                 fastest.passes.Value()) < kPaidRatio;
}

// Returns the device-share hint of `device`, one of the devices of
// `shares`, which rendered `passes`. `kept` lists the devices that paid,
// for --devices.
Hint DeviceShareHint(const DeviceShares& shares, const DevicePasses& device,
                     const NodePasses& passes, std::string_view kept) {
  const DevicePasses& fastest = *passes.fastest;
  return {
      .rule = "device-share",
      .render_node = shares.render_node,
      .device = device.device,
      .figures =
          {
              CountFigure("device_passes", device.passes.Value()),
              CountFigure("fastest_device_passes", fastest.passes.Value()),
              CountFigure("render_node_passes", passes.total.Value()),
              SecondsFigure("render_seconds", shares.rendering),
          },
      .finding = std::format(
          "{} of {} rendered {} of the frame's passes, {:.1} as many as {}'s "
          "{}: too few to pay for what it costs the other devices.",
          device.device, shares.render_node,
          base::diagnostic::FormatCount(device.passes.Value()),
          base::quantity::ShareOf(device.passes.Value(),
                                  fastest.passes.Value()),
          fastest.device,
          base::diagnostic::FormatCount(fastest.passes.Value())),
      .remedy = std::format(
          "Render on the other devices alone, with umbra render or umbra join "
          "on {}:\n--devices={}",
          shares.render_node, kept),
  };
}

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

std::vector<Hint> DeviceShareHints(const DeviceShares& shares) {
  const NodePasses passes = PassesOf(shares);
  std::vector<Hint> hints;
  if (shares.devices.size() < 2 || passes.fastest == nullptr ||
      passes.fastest->passes < kFewestPasses ||
      shares.rendering < kShortestPhase) {
    return hints;
  }
  std::string kept;
  for (const DevicePasses& device : shares.devices) {
    if (!IsTooFew(device, *passes.fastest)) {
      kept += (kept.empty() ? "" : ",") + device.device;
    }
  }
  for (const DevicePasses& device : shares.devices) {
    if (IsTooFew(device, *passes.fastest)) {
      hints.push_back(DeviceShareHint(shares, device, passes, kept));
    }
  }
  return hints;
}

}  // namespace umbra::contract::metric
