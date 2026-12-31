// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The warnings of the commits. This file owns how umbra warns of many prims at
// once: it counts them, and says it once.
//
// The problem. A scene of a million prims can have thousands with the same
// fault. A line for each would bury every other message. A render of many
// frames also commits once per frame, so each of those lines would come again
// and again.
//
// The solution has two parts.
//
// Tallies. Each kind of fault has a tally. While the commit goes through the
// prims, the tally counts those with the fault, and remembers the first. At the
// end, the commit writes one line per tally. It says how many prims have the
// fault, and names one to begin looking at:
//
//   warning: usd: 3 prims change topology within the shutter, rendered
//   without motion blur (first /World/fluid)
//
// Once per render. The ledger keeps the text of every warning logged. A warning
// whose text is already there is not logged again. So a fault that stays the
// same over a hundred frames gives one line. If a later frame finds 4 prims
// where there were 3, its text differs, and it gives a line of its own.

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

// Logs the warnings of one commit, except those that an earlier commit of the
// render logged word for word.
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

// The prims whose motion is not rendered as the scene gives it, for the
// warnings that report them. A prim that moves while the shutter is open has
// motion samples, its place or its points at several moments
// (include/umbra/render/frontend/delegate/motion_samples.h). Two kinds of
// prim lose some of that:
// - a prim whose topology changes within the shutter, so that the triangles
//   of one moment do not match those of another. It renders without blur;
// - a prim with more samples than umbra takes. It gets fewer, spread evenly.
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
