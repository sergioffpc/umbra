// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The commit of the lights to the devices, as the change set, and the
// warnings about them. A light's emission and shaping are explained in
// src/delegate/light.h; here a light is only added, updated or removed.
//
// How the lights commit:
//   1. Commit every light that targets no portals, then the domes that do:
//      a dome needs the ids its portals hold once committed.
//   2. For each light, count it: an unsupported type, a portal no dome
//      guides, its motion outcome, and, if it synced since the last
//      commit, its notes, what the devices leave out of its light, and its
//      fatal error.
//   3. A light that is not committed (hidden, without an instance, or a
//      portal no dome guides) is removed from the ledger, its textures
//      released and its removal recorded.
//   4. A light that synced is held: a dome gets its portals' ids, the
//      textures it reads replace those it read, and it is added or
//      updated whole. A light that did not sync is left as the devices
//      hold it.

#include "commit_lights.h"

#include <pxr/usd/sdf/path.h>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "commit_warnings.h"
#include "host_copy.h"
#include "hydra.h"
#include "ledger.h"
#include "light.h"
#include "umbra/core/plural.h"
#include "umbra/device/render_data.h"

namespace umbra::delegate::internal {
namespace {

// The texture of `light`'s shape, if any: a rect light's or a dome's, the
// only shapes that take one.
std::vector<host::Texture> TexturesOf(const host::Light& light) {
  std::optional<host::Texture> texture;
  if (const auto* const rect = std::get_if<host::Light::Rect>(&light.shape)) {
    texture = rect->texture;
  } else if (const auto* const dome =
                 std::get_if<host::Light::Dome>(&light.shape)) {
    texture = dome->texture;
  }
  if (!texture.has_value()) {
    return {};
  }
  return {std::move(*texture)};
}

// Why the devices sample no light of the kind or the size of a shape, or
// nothing when they sample it.
struct NotSampled {
  using Reason = std::string_view;
  static Reason OfArea(double area) { return area > 0.0 ? "" : "no area"; }

  Reason operator()(const host::Light::Sphere& sphere) const {
    return OfArea(sphere.radius.Value());
  }
  Reason operator()(const host::Light::Rect& rect) const {
    return OfArea(rect.width.Value() * rect.height.Value());
  }
  Reason operator()(const host::Light::Disk& disk) const {
    return OfArea(disk.radius.Value());
  }
  Reason operator()(const host::Light::Cylinder& cylinder) const {
    return OfArea(cylinder.length.Value() * cylinder.radius.Value());
  }
  Reason operator()(const host::Light::Distant& /*distant*/) const {
    return "a DistantLight";
  }
  Reason operator()(const host::Light::Dome& /*dome*/) const {
    return "a DomeLight";
  }
  Reason operator()(const host::Light::Portal& /*portal*/) const { return ""; }
};

}  // namespace

std::vector<LightNote> NotesOfSampling(const host::Light& light) {
  std::vector<LightNote> notes;
  const std::string_view not_sampled = std::visit(NotSampled(), light.shape);
  if (!not_sampled.empty()) {
    notes.push_back({
        .issue = LightIssue::kNotSampled,
        .detail = std::string(not_sampled),
    });
    return notes;
  }
  const auto* const rect = std::get_if<host::Light::Rect>(&light.shape);
  if (rect != nullptr && rect->texture.has_value()) {
    notes.push_back({.issue = LightIssue::kTextureNotSampled, .detail = {}});
  }
  if (light.ies_profile.has_value()) {
    notes.push_back({.issue = LightIssue::kIesSpread, .detail = {}});
  }
  return notes;
}

void Lights::Release(const HeldLight& held) {
  textures_->Unread(held.textures);
  changes_->RemoveLight(held.id);
}

void Lights::Count(const pxr::SdfPath& path, const LightPrim& light) {
  if (light.state() == LightState::kUnsupported) {
    unsupported_[light.unsupported_type()].Add(path);
  }
  if (!IsCommitted(path, light)) {
    if (light.IsPortal() && light.IsPlaced()) {
      unguided_.Add(path);
    }
    return;
  }
  motion_->Add(path, light.motion_outcome());
  // A light that did not sync was counted when it last did: its notes
  // were reported then.
  if (!light.IsChanged()) {
    return;
  }
  if (light.fatal().has_value() && !fatal_.has_value()) {
    fatal_ = light.fatal();
  }
  for (const LightNote& note : light.notes()) {
    issues_[note.issue].Add(path, note.detail);
  }
  for (const LightNote& note : NotesOfSampling(light.light())) {
    issues_[note.issue].Add(path, note.detail);
  }
}

void Lights::AssignPortals(const pxr::SdfPath& path, LightPrim& light) {
  std::vector<device::LightId> ids;
  std::optional<pxr::SdfPath> ignored;
  for (const pxr::SdfPath& target : light.portals()) {
    const auto portal = prims_->lights.find(target);
    if (portal == prims_->lights.end() || !portal->second->IsPortal()) {
      ignored = ignored.value_or(target);
      continue;
    }
    // Only a portal committed has an id: CommitAll committed it first.
    const HeldLight* const held = ledger_->lights.Find(target);
    if (prims_->guided_portals.contains(target) && held != nullptr) {
      ids.push_back(held->id);
    }
  }
  if (ignored.has_value()) {
    not_portals_.Add(path, ignored->GetString());
  }
  light.AssignPortals(ids);
}

void Lights::CommitAll() {
  for (const auto& [path, light] : prims_->lights) {
    if (light->portals().empty()) {
      Commit(path, *light);
    }
  }
  for (const auto& [path, light] : prims_->lights) {
    if (!light->portals().empty()) {
      Commit(path, *light);
    }
  }
}

void Lights::Commit(const pxr::SdfPath& path, LightPrim& light) {
  Count(path, light);
  if (!IsCommitted(path, light)) {
    ledger_->lights.Remove(path,
                           [this](const HeldLight& held) { Release(held); });
    return;
  }
  if (!light.IsChanged()) {
    return;
  }
  AssignPortals(path, light);
  const auto [entry, added] = ledger_->lights.Hold(path);
  HeldLight& held = entry.second;
  textures_->Swap(held.textures, TexturesOf(light.light()));
  if (added) {
    changes_->AddLight(held.id, light.light());
  } else {
    changes_->UpdateLight(held.id, light.light());
  }
}

void Lights::RemoveGone(const SyncedPrims& prims) {
  ledger_->lights.RemoveMissing(
      prims.lights, [this](const HeldLight& held) { Release(held); });
}

void Lights::Report(Warnings& warnings) const {
  for (const auto& [type, tally] : unsupported_) {
    ReportUnsupported(type, tally, warnings);
  }
  for (const auto& [issue, tally] : issues_) {
    ReportLightIssue(issue, tally, warnings);
  }
  if (unguided_.count() > 0) {
    warnings.Warn(std::format(
        "{} {} in no rendered dome light's portals; left out ({})",
        unguided_.count(),
        core::Plural(unguided_.count(), "PortalLight is", "PortalLights are"),
        unguided_.First()));
  }
  if (not_portals_.count() > 0) {
    warnings.Warn(std::format(
        "{} {} a prim that is not a PortalLight as a portal; ignored ({}: {})",
        not_portals_.count(),
        core::Plural(not_portals_.count(), "dome light targets",
                     "dome lights target"),
        not_portals_.First(), not_portals_.detail()));
  }
}

void ReportLightLinking(const SyncedPrims& prims, Warnings& warnings) {
  Tally linked;
  for (const auto& [path, light] : prims.lights) {
    if (light->IsChanged() && light->linking() == LightLinking::kLinked) {
      linked.Add(path);
    }
  }
  if (linked.count() > 0) {
    warnings.Warn(std::format(
        "{} {} geometry, which umbra does not: every light lights everything "
        "({})",
        linked.count(),
        core::Plural(linked.count(), "light links", "lights link"),
        linked.First()));
  }
}

}  // namespace umbra::delegate::internal
