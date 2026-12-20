// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The rules about one device of a render node, and how each words its hint.
// The rules, and their thresholds, are in
// include/umbra/contract/metric/hints.h.
//
// 1. device-throttled. Each heartbeat of a render node says whether each
//    device was slowed down. The coordinator node counts the time between
//    heartbeats that said so, by reason. The hint names the reason of the
//    longer time.
// 2. device-share. The devices of a render node take its passes from one
//    counter, and the faster device comes back more often
//    (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). So
//    the passes of two devices are in the ratio of their speeds. A device
//    also costs the others: its host thread and its arena take cores, and
//    its film is one more to merge. Say a slow device renders p passes, and
//    slows the fastest device, of P passes, by a share δ. It pays for itself
//    when it renders more than the fastest device loses:
//
//      p / P > δ / (1 − δ)
//
//    The combined case of BM_Render measures δ: the GPU's rate beside the
//    CPU against its rate alone
//    (benchmarks/device/pipeline/render_throughput.h). kPaidRatio is the
//    middle of the δ / (1 − δ) it measured. A device near it is about even:
//    leaving it out changes the render node's speed by a few percent either
//    way. A device far under it costs more than it renders. The remedy lists
//    the devices that pay, for --devices. umbra never leaves a device out on
//    its own
//    (docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md).
//
//    A device is weighed against the fastest, not the render node's total.
//    So many devices of one speed pay, however small each one's share. The
//    fastest device must have rendered kFewestPasses, 1 / kPaidRatio. With
//    fewer, a device with no pass may have found none to take.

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
// beside one GPU, over the plane and the cloud at 1080p and 256 passes (see
// the file's description).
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
