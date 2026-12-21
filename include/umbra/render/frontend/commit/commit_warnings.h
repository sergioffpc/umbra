// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The warnings of the commits. Each warning reports the prims of one kind
// at fault, by their count and the first. Each warning is logged once.
//
// A stage of a million prims can have thousands at fault for the same
// reason. One line per reason, with how many and which first, keeps the log
// readable. A render of many frames commits once per frame. So the ledger
// keeps every warning logged, and a later commit logs only what is new.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/base/quantity/quantity_format.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/delegate/motion_samples.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::commit {

// The warnings of the commits, each logged once. A commit that finds the
// same prims at fault as an earlier commit does not log them again.
class Warnings {
 public:
  // Records what it logs into the ledger's set `logged`, which outlives the
  // commit.
  explicit Warnings(std::set<std::string>& logged UMBRA_LIFETIMEBOUND)
      : logged_(&logged) {}

  // Logs `message`, unless a commit logged it before.
  void Warn(std::string message);

 private:
  // Every warning logged by this render's commits, word for word.
  std::set<std::string>* logged_;
};

// Is the tag of the prims a warning reports.
struct WarnedPrim {
  using Rep = std::uint64_t;
};

// How many prims a warning reports.
using PrimCount = base::quantity::Count<WarnedPrim>;

// The prims of one kind that a warning reports. It holds their count and
// the first, with a detail of the first.
class Tally {
 public:
  // Counts the prim at `path`. The first prim counted keeps its path and its
  // `detail`, such as why it is at fault.
  void Add(const pxr::SdfPath& path, std::string_view detail = {});

  // See count_.
  [[nodiscard]] PrimCount count() const { return count_; }
  // Whether it counts no prim.
  [[nodiscard]] bool IsEmpty() const { return count_ == PrimCount(); }
  // Names the first prim: "/World/Car/Body" when there is one prim, and
  // "first /World/Car/Body" when there are more.
  [[nodiscard]] std::string First() const;
  // The path of the first prim, such as "/World/Car/Body".
  [[nodiscard]] const std::string& first_path() const UMBRA_LIFETIMEBOUND {
    return first_;
  }
  // The detail of the first prim. It is empty when the prim had none.
  [[nodiscard]] const std::string& detail() const UMBRA_LIFETIMEBOUND {
    return detail_;
  }

 private:
  // The prims counted, one per Add. A warning reports this number.
  PrimCount count_;
  // The path of the first prim counted.
  std::string first_;
  // The detail of the first prim counted.
  std::string detail_;
};

// The prims whose motion sampling changed, for the warnings that report
// them.
class MotionTallies {
 public:
  // Counts the prim at `path` by what resampling did with its motion. A
  // prim sampled as authored is not counted.
  void Add(const pxr::SdfPath& path, delegate::MotionOutcome outcome);

  // Reports one warning for each tally that counts a prim:
  //
  //   warning: usd: 3 prims change topology within the shutter, rendered
  //   without motion blur (first /World/fluid)
  //   warning: usd: 2 prims have more than 16 motion samples over the
  //   shutter, resampled down to 16 (first /World/sim)
  void Report(Warnings& warnings) const;

 private:
  // The prims whose topology changes within the shutter.
  Tally changing_;
  // The prims resampled down to kMaxMotionSamples.
  Tally resampled_;
};

// Warns of the lights in `tally` that have `issue`, in kIssueWords' words.
// With the `prefix` "mesh ", the warning is about mesh lights.
void ReportLightIssue(delegate::LightIssue issue, const Tally& tally,
                      Warnings& warnings, std::string_view prefix = {});

// Warns of the prims in `tally`, whose type `type` umbra does not render.
// The prims are left out.
void ReportUnsupported(std::string_view type, const Tally& tally,
                       Warnings& warnings);

}  // namespace umbra::render::frontend::commit

UMBRA_ASSUME_NONNULL_END
