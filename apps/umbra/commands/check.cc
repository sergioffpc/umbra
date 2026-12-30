// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How `umbra check` estimates a scene's frames on the machine's devices. See
// apps/umbra/commands/check.h for what it says.
//
// 1. It reads the options: the devices, the frames, and --json.
// 2. It initializes the libraries, and reads the render plan without the
//    payloads, for the settings' path and the stage's time codes.
// 3. It reads the hardware and makes the devices: every one of the machine, or
//    those that --devices names.
// 4. It opens a session without passes on those devices, which loads the
//    whole stage, and estimates each frame (Session::EstimateFrame).
// 5. Each device's estimate of each frame becomes a memory tree, placed by
//    the stage's paths. The devices are judged and grouped
//    (device::pipeline::GroupDevices), and the hints read each group that
//    may not fit.
// 6. It prints the text or the line of JSON (check_json.h), and exits by
//    whether a device fits.

#include "commands/check.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "command_line.h"
#include "commands/check_json.h"
#include "commands/command.h"
#include "devices.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/hints.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/coordinator/directory/frames.h"
#include "umbra/device/pipeline/memory_check.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/device/pipeline/memory_tree.h"
#include "umbra/render/frontend/session/frame_estimate.h"
#include "umbra/render/frontend/session/memory_hints.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra::commands {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::quantity::FrameIndex;
using ::umbra::base::quantity::TimeCode;
using ::umbra::device::pipeline::CheckedDevice;
using ::umbra::device::pipeline::DeviceGroup;
using ::umbra::render::frontend::session::FrameEstimate;

// What `umbra check` checks, from its command line.
struct CheckRequest {
  // The scene's file. It views argv.
  std::string_view scene;
  // The name of the RenderSettings prim, or empty for the stage's. It views
  // argv.
  std::string_view settings;
  // The devices that --devices asks for, or none for every device.
  std::optional<devices::DeviceChoice> devices;
  // The frames that --frames asks for, or none for the stage's first.
  std::optional<coordinator::directory::FrameRange> frames;
  // Whether the output is one line of JSON.
  CheckOutput output = CheckOutput::kText;
};

// Reads the command line of `check`. Fails with kInvalidArgument as SceneOf,
// ParseDevices and ParseFrames do.
std::expected<CheckRequest, Error> ParseCheck(const cli::ParsedCommand& check) {
  const auto scene = SceneOf(check);
  if (!scene.has_value()) {
    return std::unexpected(scene.error());
  }
  CheckRequest request{
      .scene = *scene,
      .settings = check.Value("render-settings"),
      .devices = std::nullopt,
      .frames = std::nullopt,
      .output =
          check.Count("json") > 0 ? CheckOutput::kJson : CheckOutput::kText,
  };
  if (check.Count("devices") > 0) {
    auto choice = devices::ParseDevices(check.Value("devices"));
    if (!choice.has_value()) {
      return std::unexpected(choice.error());
    }
    request.devices = *std::move(choice);
  }
  if (check.Count("frames") > 0) {
    const auto frames =
        coordinator::directory::ParseFrames(check.Value("frames"));
    if (!frames.has_value()) {
      return std::unexpected(frames.error());
    }
    request.frames = *frames;
  }
  return request;
}

// The time codes that `request` checks, with the stage's of `plan`. Fails
// with kInvalidArgument when --frames gives more frames than a run holds.
std::expected<std::vector<std::optional<TimeCode>>, Error> TimeCodesOf(
    const CheckRequest& request,
    const render::frontend::session::RenderPlan& plan) {
  if (!request.frames.has_value()) {
    if (!plan.time_codes.has_value()) {
      return std::vector<std::optional<TimeCode>>{std::nullopt};
    }
    return std::vector<std::optional<TimeCode>>{plan.time_codes->start};
  }
  const auto frames = coordinator::directory::Frames::Of(
      *request.frames, base::quantity::TimeCodeInterval(1.0));
  if (!frames.has_value()) {
    return std::unexpected(frames.error());
  }
  std::vector<std::optional<TimeCode>> times;
  for (FrameIndex frame; frame < FrameIndex(frames->count().Value()); ++frame) {
    times.push_back(frames->At(frame));
  }
  return times;
}

// The devices that `request` checks, of the machine's hardware: those that
// --devices names, or every one. Reports the error and returns the exit
// status on a failure.
std::expected<std::vector<devices::RenderDevice>, int> ChosenDevices(
    const CheckRequest& request) {
  const auto hardware = request.devices.has_value()
                            ? devices::ReadHardwareFor(request.devices->kind)
                            : devices::ReadHardware();
  if (!hardware.has_value()) {
    return std::unexpected(Failure(hardware.error()));
  }
  if (!request.devices.has_value()) {
    return devices::RenderDevices(*hardware);
  }
  auto chosen = devices::ResolveDevices(*request.devices, *hardware);
  if (!chosen.has_value()) {
    return std::unexpected(
        UsageError(Error(chosen.error().code(),
                         std::format("check: {}", chosen.error().message()))));
  }
  return *std::move(chosen);
}

// The names of `devices`, joined by commas: "gpu0, gpu1".
std::string JoinedNames(std::span<const std::string> devices) {
  std::string names;
  for (const std::string& device : devices) {
    names += names.empty() ? device : ", " + device;
  }
  return names;
}

// The name of the frame at `time_code`: "frame 1001", or "frame default".
std::string FrameName(std::optional<TimeCode> time_code) {
  return time_code.has_value() ? std::format("frame {}", *time_code)
                               : std::string("frame default");
}

// The devices of a check, with their trees of each frame, and the facts of
// each frame that the hints read.
struct CheckedFrames {
  // The devices, in the order they were made.
  std::vector<CheckedDevice> devices;
  // What the session found of each frame, in the order of the frames. The
  // devices' estimates are taken out.
  std::vector<FrameEstimate> frames;
};

// Adds `estimate`, of one frame, to `checked`: each device's tree, placed by
// the estimate's stage paths. Fails with the first device's error.
std::expected<void, Error> AddFrame(FrameEstimate estimate,
                                    CheckedFrames& checked) {
  for (std::size_t device = 0; device < estimate.devices.size(); ++device) {
    auto& held = estimate.devices.at(device);
    CheckedDevice& into = checked.devices.at(device);
    if (!held.has_value()) {
      return std::unexpected(
          Error(held.error().code(),
                std::format("{}: {}", into.name, held.error().message())));
    }
    auto tree = device::pipeline::BuildMemoryTree(*held, estimate.stage);
    if (!tree.has_value()) {
      return std::unexpected(tree.error());
    }
    into.capacity = held->capacity;
    into.frames.push_back(*std::move(tree));
  }
  estimate.devices.clear();
  checked.frames.push_back(std::move(estimate));
  return {};
}

// Estimates each frame at `times` on `chosen`, made as `created`, through a
// session on `scene` with the settings at `settings_path`.
std::expected<CheckedFrames, Error> EstimateFrames(
    std::string_view scene, const std::string& settings_path,
    std::span<const std::optional<TimeCode>> times,
    std::span<const devices::RenderDevice> chosen,
    const devices::CreatedDevices& created) {
  auto session = render::frontend::session::OpenSession(
      scene, {.settings = settings_path, .passes = nullptr}, created.devices);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  CheckedFrames checked;
  for (const devices::RenderDevice& device : chosen) {
    checked.devices.push_back({
        .name = device.name,
        .kind = device.kind(),
        .capacity = {},
        .frames = {},
    });
  }
  for (std::size_t frame = 0; frame < times.size(); ++frame) {
    auto estimate = (*session)->EstimateFrame(
        FrameIndex(static_cast<FrameIndex::Rep>(frame)),
        times.subspan(frame).front());
    if (!estimate.has_value()) {
      return std::unexpected(estimate.error());
    }
    if (auto added = AddFrame(*std::move(estimate), checked);
        !added.has_value()) {
      return std::unexpected(added.error());
    }
  }
  return checked;
}

// The diced meshes of `tree`, of a frame whose diced paths are `diced`.
std::vector<render::frontend::session::DicedMesh> DicedMeshesOf(
    const device::pipeline::MemoryTree& tree,
    const std::set<std::string>& diced) {
  std::vector<render::frontend::session::DicedMesh> meshes;
  for (const device::pipeline::MemoryNode& node : tree.nodes) {
    if (node.prim.has_value() &&
        std::holds_alternative<contract::prim::PrototypeId>(*node.prim) &&
        diced.contains(node.path)) {
      meshes.push_back({
          .path = node.path,
          .bytes = node.bytes.total(),
          .triangles =
              node.triangles.value_or(contract::metric::TriangleCount()),
      });
    }
  }
  return meshes;
}

// The hints of `groups`, whose devices and frames `checked` holds, at
// `times`. A group that fits gives none.
std::vector<contract::metric::Hint> HintsOf(
    std::span<const DeviceGroup> groups, const CheckedFrames& checked,
    std::span<const std::optional<TimeCode>> times) {
  std::vector<contract::metric::Hint> hints;
  for (const DeviceGroup& group : groups) {
    if (!group.capacity.has_value() ||
        group.judgment.bytes.maximum <= *group.capacity) {
      continue;
    }
    const std::size_t frame = group.frame.Position();
    const auto device = std::ranges::find(
        checked.devices, group.devices.front(), &CheckedDevice::name);
    if (device == checked.devices.end() || frame >= device->frames.size()) {
      continue;
    }
    const FrameEstimate& facts = checked.frames.at(frame);
    const std::set<std::string> diced(facts.diced.begin(), facts.diced.end());
    const render::frontend::session::MemoryShortfall shortfall{
        .devices = JoinedNames(group.devices),
        .bytes = group.judgment.bytes,
        .capacity = *group.capacity,
        .label = FrameName(times.subspan(frame).front()),
    };
    auto hint = render::frontend::session::DicingHint(
        shortfall, DicedMeshesOf(device->frames.at(frame), diced),
        facts.dicing_rate);
    if (hint.has_value() &&
        std::ranges::none_of(hints, [&](const contract::metric::Hint& other) {
          return contract::metric::IsSameFinding(*hint, other);
        })) {
      hints.push_back(*std::move(hint));
    }
  }
  return hints;
}

// Prints what `checked`, at `times`, found of `request`'s scene with the
// settings of `plan`, and returns the exit status of the check.
int Reported(const CheckRequest& request,
             const render::frontend::session::RenderPlan& plan,
             std::span<const std::optional<TimeCode>> times,
             const CheckedFrames& checked) {
  const std::vector<DeviceGroup> groups =
      device::pipeline::GroupDevices(checked.devices);
  std::vector<std::string> names;
  for (const std::optional<TimeCode>& time : times) {
    names.push_back(FrameName(time));
  }
  const std::vector<contract::metric::Hint> hints =
      HintsOf(groups, checked, times);
  const CheckReport report{
      .scene = request.scene,
      .settings = plan.settings,
      .times = times,
      .names = names,
      .groups = groups,
      .hints = hints,
  };
  if (const int printed = PrintCheck(report, request.output);
      printed != kExitSuccess) {
    return printed;
  }
  return device::pipeline::HasFittingGroup(groups) ? kExitSuccess
                                                   : kExitFailure;
}

// Runs the check of `request` once its options are read.
int CheckOf(const CheckRequest& request) {
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return Failure(initialized.error());
  }
  const auto plan = ReadScenePlan(request.scene, request.settings);
  if (!plan.has_value()) {
    return plan.error();
  }
  const auto times = TimeCodesOf(request, *plan);
  if (!times.has_value()) {
    return UsageError(times.error());
  }
  const auto chosen = ChosenDevices(request);
  if (!chosen.has_value()) {
    return chosen.error();
  }
  const auto created = devices::CreateDevices(*chosen);
  if (!created.has_value()) {
    return Failure(created.error());
  }
  const auto checked = EstimateFrames(request.scene, plan->settings_path,
                                      *times, *chosen, *created);
  if (!checked.has_value()) {
    return Refused(checked.error());
  }
  return Reported(request, *plan, *times, *checked);
}

}  // namespace

int Check(const cli::ParsedCommand& check) {
  const auto request = ParseCheck(check);
  if (!request.has_value()) {
    return UsageError(request.error());
  }
  return CheckOf(*request);
}

}  // namespace umbra::commands
