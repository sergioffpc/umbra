// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the warnings of the commits are worded, and logged once.
// include/umbra/render/frontend/commit/commit_warnings.h says why they are
// tallied rather than logged per prim.
//
// 1. A tally counts the prims at fault, and keeps the first with its detail.
// 2. Each warning is a sentence. It gives the count, then its noun and verb in
//    the singular or the plural, then the first prim. When there are more, the
//    word "first" comes before its path: "first /World/fluid".
// 3. The ledger keeps the set of warnings logged. A warning already in the set
//    is not logged again.

#include "umbra/render/frontend/commit/commit_warnings.h"

#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <set>
#include <string>
#include <string_view>

#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/delegate/motion_samples.h"

namespace umbra::render::frontend::commit {
namespace {

// The words of the warning about one LightIssue, for one light and for
// more. The warning reads:
//
//   {count} {subject} {predicate} ({first}{: detail})
struct IssueWords {
  // The issue these words report.
  delegate::LightIssue issue;
  // For one light, then for more.
  std::array<std::string_view, 2> subject;
  // For one light, then for more.
  std::array<std::string_view, 2> predicate;
};

// The words of every LightIssue that a warning reports. ReportLightIssue
// logs nothing for an issue missing here.
constexpr std::array<IssueWords, 14> kIssueWords = {
    IssueWords{
        .issue = delegate::LightIssue::kFilters,
        .subject = {"light has", "lights have"},
        .predicate =
            {
                "light filters, which umbra does not take yet; ignored",
                "light filters, which umbra does not take yet; ignored",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kIesProfileNotRead,
        .subject = {"light's IES profile is", "lights' IES profiles are"},
        .predicate =
            {
                "not read, rendered without it",
                "not read, rendered without them",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kIesTiltNotRead,
        .subject =
            {
                "light's IES profile has TILT data that is",
                "lights' IES profiles have TILT data that is",
            },
        .predicate =
            {
                "not read, rendered without it",
                "not read, rendered without it",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kIesAngleScale,
        .subject = {"light rescales", "lights rescale"},
        .predicate =
            {
                "the angles of its IES profile (shaping:ies:angleScale), "
                "which umbra does not: lights are physical",
                "the angles of their IES profiles (shaping:ies:angleScale), "
                "which umbra does not: lights are physical",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kNonPositiveTemperature,
        .subject = {"light enables", "lights enable"},
        .predicate =
            {
                "a color temperature not above 0 K; its color is used alone",
                "a color temperature not above 0 K; their color is used alone",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kDiffuseSpecular,
        .subject = {"light scales", "lights scale"},
        .predicate =
            {
                "its diffuse or specular contribution, which umbra does not: "
                "lights are physical",
                "their diffuse or specular contribution, which umbra does not: "
                "lights are physical",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kFocus,
        .subject = {"light focuses", "lights focus"},
        .predicate =
            {
                "its emission (shaping:focus), which umbra does not: lights "
                "are physical",
                "their emission (shaping:focus), which umbra does not: lights "
                "are physical",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kConeSoftness,
        .subject = {"light softens", "lights soften"},
        .predicate =
            {
                "the edge of its cone, which umbra does not: lights are "
                "physical",
                "the edge of their cone, which umbra does not: lights are "
                "physical",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kShadowControls,
        .subject = {"light authors", "lights author"},
        .predicate =
            {
                "shadow controls (ShadowAPI), which umbra does not take: "
                "lights are physical",
                "shadow controls (ShadowAPI), which umbra does not take: "
                "lights are physical",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kColorNotConverted,
        .subject = {"light's color does", "lights' colors do"},
        .predicate =
            {
                "not convert into ACEScg, rendered white",
                "not convert into ACEScg, rendered white",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kTextureNotRead,
        .subject = {"light texture is", "light textures are"},
        .predicate =
            {
                "not read, rendered with its light's color",
                "not read, rendered with their light's color",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kNotSampled,
        .subject = {"light lights", "lights light"},
        .predicate = {"no surface", "no surface"},
    },
    IssueWords{
        .issue = delegate::LightIssue::kTextureNotSampled,
        .subject = {"light emits", "lights emit"},
        .predicate =
            {
                "its color alone, without its texture",
                "their color alone, without their texture",
            },
    },
    IssueWords{
        .issue = delegate::LightIssue::kIesSpread,
        .subject = {"light spreads", "lights spread"},
        .predicate =
            {
                "the mean of its IES profile evenly over its directions",
                "the mean of their IES profiles evenly over their directions",
            },
    },
};

}  // namespace

void Warnings::Warn(std::string message) {
  // insert reports whether the message is new to this render.
  if (logged_->insert(message).second) {
    UMBRA_LOG_WARNING(kUsd, "{}", message);
  }
}

void Tally::Add(const pxr::SdfPath& path, std::string_view detail) {
  if (IsEmpty()) {
    first_ = path.GetString();
    detail_ = detail;
  }
  count_ += PrimCount(1);
}

std::string Tally::First() const {
  return count_ == PrimCount(1) ? first_ : "first " + first_;
}

void MotionTallies::Add(const pxr::SdfPath& path,
                        delegate::MotionOutcome outcome) {
  switch (outcome) {
    case delegate::MotionOutcome::kSampled:
      break;
    case delegate::MotionOutcome::kResampledDown:
      resampled_.Add(path);
      break;
    case delegate::MotionOutcome::kTopologyChanges:
      changing_.Add(path);
      break;
  }
}

void MotionTallies::Report(Warnings& warnings) const {
  if (!changing_.IsEmpty()) {
    warnings.Warn(std::format(
        "{} {} topology within the shutter, rendered without motion blur "
        "({})",
        changing_.count(),
        base::diagnostic::Plural(changing_.count().Value(), "prim changes",
                                 "prims change"),
        changing_.First()));
  }
  if (!resampled_.IsEmpty()) {
    warnings.Warn(
        std::format("{} {} more than {} motion samples over the "
                    "shutter, resampled down to {} ({})",
                    resampled_.count(),
                    base::diagnostic::Plural(resampled_.count().Value(),
                                             "prim has", "prims have"),
                    delegate::kMaxMotionSamples, delegate::kMaxMotionSamples,
                    resampled_.First()));
  }
}

void ReportLightIssue(delegate::LightIssue issue, const Tally& tally,
                      Warnings& warnings, std::string_view prefix) {
  const auto* const words =
      std::ranges::find(kIssueWords, issue, &IssueWords::issue);
  if (words == kIssueWords.end()) {
    return;
  }
  const std::size_t form = tally.count() == PrimCount(1) ? 0 : 1;
  warnings.Warn(std::format("{} {}{} {} ({}{}{})", tally.count(), prefix,
                            words->subject.at(form), words->predicate.at(form),
                            tally.First(), tally.detail().empty() ? "" : ": ",
                            tally.detail()));
}

void ReportUnsupported(std::string_view type, const Tally& tally,
                       Warnings& warnings) {
  warnings.Warn(std::format(
      "{} {} {} not supported yet; left out ({})", tally.count(), type,
      base::diagnostic::Plural(tally.count().Value(), "prim", "prims"),
      tally.First()));
}

}  // namespace umbra::render::frontend::commit
