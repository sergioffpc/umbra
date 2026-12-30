// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Whether a frame fits a device, and the text that says so: the verdicts of
// `umbra check`
// (docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md).
// This file owns the verdicts, and the layout of their text.
//
// The problem. A device's estimate of a frame is a range of bytes
// (include/umbra/contract/metric/byte_range.h), and a device has a capacity,
// the bytes of its memory. A user wants one answer per device: will the frame
// fit? A machine often has several devices of the same kind and size, and the
// same answer for each of them, said once, reads best.
//
// The solution. Each device gets one of three verdicts, from its range and its
// capacity:
//
//   range:              ├══════════════════┤
//                     minimum            maximum
//
//   capacity:      ▲                            it does not fit, by
//                                               minimum − capacity
//   capacity:                ▲                  it cannot tell
//   capacity:                          ▲        it fits
//
// - It fits when the maximum fits the capacity.
// - It does not fit when even the minimum does not, by the bytes too many.
// - It cannot tell when the capacity lies within the range. The kind of memory
//   whose range is widest decides it, so the text names that kind.
//
// A device that does not know its capacity gets no verdict. The check never
// says that a frame fits when its maximum does not.
//
// Several frames. A check of several frames judges each device by the frame
// it fits worst: a frame that does not fit before one that cannot tell, and of
// two alike, the one of the larger maximum. Its tree is merged over the frames
// (MergeFrames): each node holds its largest range over the frames, and the
// frame of that range.
//
// Groups. The devices of the same kind and capacity, with the same estimate,
// are one group, and share one line. The text of a group that fits is its line
// alone. Under the line of any other group comes its tree, cut for a person
// (include/umbra/device/pipeline/memory_tree.h, CutForDisplay), as `du` shows
// a directory tree:
//
//   gpu0, gpu1: it does not fit. 24.6 GiB, of 16 GiB each: 8.6 GiB too much.
//
//     22.1 GiB  /World
//       12 GiB  ├── Facade
//      6.3 GiB  ├── Trees                38400000 triangles
//      2.9 GiB  ├── Ground
//      0.9 GiB  └── the rest             7 nodes
//      2.5 GiB  not of a prim            films 1.4 GiB, paths 0.8 GiB
//
//   cpu0, cpu1: it fits. 23.2 – 25.8 GiB, of 128 GiB each.
//
// A node whose path lies under its parent's shows the rest of its path,
// "Facade" under "/World", and the rest of a parent shows "the rest". Any
// other node, a prototype that a placed node holds or a texture, shows its
// whole name, or "…/" and its last name when the path is long.
//
// A range is "minimum – maximum", and bytes that are known are one number.
// Bytes are written as every figure of umbra is
// (include/umbra/base/quantity/quantity_format.h).

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/device/pipeline/memory_tree.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// Whether a frame fits a device (see the top of this file).
enum class Verdict : std::uint8_t {
  // Its maximum fits the capacity.
  kFits,
  // Its capacity lies within the range.
  kCannotTell,
  // Even its minimum does not fit.
  kDoesNotFit,
  // The device does not know its capacity.
  kNoCapacity,
};

// A device's verdict on a frame, with what its text says.
struct Judgment {
  // The verdict.
  Verdict verdict = Verdict::kNoCapacity;
  // The frame's whole estimate on the device.
  contract::metric::ByteRange bytes;
  // The bytes too many, minimum − capacity, of kDoesNotFit. 0 otherwise.
  base::quantity::Bytes too_much{0};
  // The kind whose range is widest, of kCannotTell: the kind that decides.
  // None otherwise.
  std::optional<contract::metric::MemoryKind> deciding;
};

// The verdict on a frame whose estimate is `bytes`, by kind, on a device of
// `capacity` bytes, or of none it knows.
[[nodiscard]] Judgment Judge(const contract::metric::RangeByKind& bytes,
                             std::optional<base::quantity::Bytes> capacity);

// The tree of one device over several frames, `frames`, each a tree that
// BuildMemoryTree gives, in the order of the frames. Nodes of the same kind
// and path under the same parent are one node. Each node holds the fields of
// the frame of its largest maximum, and that frame's position in `frames`. A
// node that only some frames have is kept. The children of each node are
// ordered again, the largest maximum first. One frame gives its tree as it
// is. No frame gives an empty tree with its root alone.
[[nodiscard]] MemoryTree MergeFrames(std::span<const MemoryTree> frames);

// One device that a check estimated.
struct CheckedDevice {
  // Its name ("gpu0").
  std::string name;
  // Its kind.
  contract::metric::DeviceKind kind = contract::metric::DeviceKind::kCpu;
  // The bytes of its memory, or none when it does not know them.
  std::optional<base::quantity::Bytes> capacity;
  // Its tree of each frame checked, in the order of the frames.
  std::vector<MemoryTree> frames;
};

// The devices that share one verdict and one line (see the top of this file).
struct DeviceGroup {
  // The names of its devices, in the order of the check.
  std::vector<std::string> devices;
  // Their kind.
  contract::metric::DeviceKind kind = contract::metric::DeviceKind::kCpu;
  // The bytes of each one's memory, or none when they do not know them.
  std::optional<base::quantity::Bytes> capacity;
  // The verdict on the frame they fit worst.
  Judgment judgment;
  // That frame, by its position among the frames checked.
  base::quantity::FrameIndex frame;
  // Their tree, merged over the frames (MergeFrames), whole.
  MemoryTree tree;
};

// The groups of `devices`, in the order of each group's first device. Two
// devices are of one group when they have the same kind and capacity, and
// their merged trees the same bytes by kind.
[[nodiscard]] std::vector<DeviceGroup> GroupDevices(
    std::span<const CheckedDevice> devices);

// Whether a device of `groups` fits every frame checked.
[[nodiscard]] bool HasFittingGroup(std::span<const DeviceGroup> groups);

// `range` for a person: "1.5 GiB" when it is exact, or when its two ends
// are written alike, and "1.2 – 1.5 GiB" otherwise. The unit is written once
// when both ends share it.
[[nodiscard]] std::string RangeText(const contract::metric::ByteRange& range);

// The names of `devices`, joined by commas, as a group's line gives them:
// "gpu0, gpu1".
[[nodiscard]] std::string DeviceNames(std::span<const std::string> devices);

// The text of `groups` (see the top of this file): each group's line, and
// under the line of a group that does not fit, cannot tell or knows no
// capacity, its tree cut for a person. A blank line comes between two groups.
// `frames` names the frames checked, in their order ("frame 1001"). With
// more than one, each line and each node says its frame.
[[nodiscard]] std::string CheckText(std::span<const DeviceGroup> groups,
                                    std::span<const std::string> frames);

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
