// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The warnings of the commits: each reports the prims of one kind at fault,
// by their count and the first, and is logged once.
//
// A stage of a million prims can have thousands at fault for the same
// reason; one line per reason, with how many and which first, keeps the log
// readable. A render of many frames commits once a frame, so the ledger
// keeps every warning logged and a later commit logs only what is new.

#ifndef UMBRA_DELEGATE_COMMIT_WARNINGS_H_
#define UMBRA_DELEGATE_COMMIT_WARNINGS_H_

#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>

#include <cstddef>
#include <set>
#include <string>
#include <string_view>

#include "light.h"
#include "motion_samples.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The warnings of the commits, each logged once: a commit that finds the
// same prims at fault as an earlier one does not log them again.
class Warnings {
 public:
  // Logs into the ledger's set `logged`, which outlives the commit.
  explicit Warnings(std::set<std::string>& logged UMBRA_LIFETIMEBOUND)
      : logged_(&logged) {}

  // Logs `message`, unless a commit logged it before.
  void Warn(std::string message);

 private:
  // Every warning logged by this render's commits, word for word.
  std::set<std::string>* logged_;
};

// The prims of one kind a warning reports: their count and the first, with
// a detail of the first.
class Tally {
 public:
  // Counts the prim at `path`; the first counted keeps its path and its
  // `detail`, such as why it is at fault.
  void Add(const pxr::SdfPath& path, std::string_view detail = {});

  // See count_.
  [[nodiscard]] std::size_t count() const { return count_; }
  // "/World/Car/Body" for one, "first /World/Car/Body" for more.
  [[nodiscard]] std::string First() const;
  // The path of the first: "/World/Car/Body".
  [[nodiscard]] const std::string& first_path() const UMBRA_LIFETIMEBOUND {
    return first_;
  }
  // The detail of the first; empty when it had none.
  [[nodiscard]] const std::string& detail() const UMBRA_LIFETIMEBOUND {
    return detail_;
  }

 private:
  // The prims counted, one per Add: the number a warning reports.
  std::size_t count_ = 0;
  // The path of the first prim counted.
  std::string first_;
  // The detail of the first prim counted.
  std::string detail_;
};

// The prims whose motion sampling changed, for the warnings that report
// them.
class MotionTallies {
 public:
  // Counts the prim at `path` by what resampling did with its motion:
  // nothing for a prim sampled as authored.
  void Add(const pxr::SdfPath& path, MotionOutcome outcome);

  // "warning: usd: 3 prims change topology within the shutter, rendered
  // without motion blur (first /World/fluid)", and "warning: usd: 2 prims
  // have more than 16 motion samples over the shutter, resampled down to
  // 16 (first /World/sim)".
  void Report(Warnings& warnings) const;

 private:
  // The prims whose topology changes within the shutter.
  Tally changing_;
  // The prims resampled down to kMaxMotionSamples.
  Tally resampled_;
};

// "warning: usd: 2 lights have light filters, which umbra does not take
// yet; ignored (first /World/key)", and so on; with the `prefix` "mesh ",
// of mesh lights.
void ReportLightIssue(LightIssue issue, const Tally& tally, Warnings& warnings,
                      std::string_view prefix = {});

// "warning: usd: 2 Volume prims not supported yet; left out (first
// /World/smoke)": the prims of `type`.
void ReportUnsupported(std::string_view type, const Tally& tally,
                       Warnings& warnings);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_COMMIT_WARNINGS_H_
