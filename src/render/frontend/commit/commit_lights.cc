// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a commit gives the lights to the devices, in the change set, and warns
// about them. include/umbra/render/frontend/delegate/light.h explains a light's
// emission and shaping. Here a light is only added, updated or removed.
//
// 1. Commit every light that targets no portals, the portals among them. Then
//    commit the dome lights that do target portals. By then each portal has its
//    id.
// 2. For each light, first tally it for the warnings:
//    a. an unsupported type;
//    b. a placed portal that no placed dome light targets;
//    c. what resampling did with its motion;
//    d. if it synced since the last commit: its notes, what the devices leave
//       out of its light, and the error that stops the render, if it has one.
// 3. Remove from the ledger a light that is not committed: hidden, without an
//    instance, or a portal that no dome light targets. Release its textures and
//    record its removal.
// 4. Hold a light that synced:
//    a. A dome light gets its portals' ids.
//    b. The textures the light reads replace those it read before.
//    c. The light is added or updated whole.
//    A light that did not sync stays as the devices hold it.

#include "commit_lights.h"

#include <pxr/usd/sdf/path.h>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/diagnostic/plural.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/light.h"
#include "umbra/render/frontend/scene/host_copy.h"

namespace umbra::render::frontend::commit {
namespace {

// The texture of `light`'s shape, if any. Only a rect light and a dome
// light take a texture.
std::vector<scene::Texture> TexturesOf(const scene::Light& light) {
  std::optional<scene::Texture> texture;
  if (const auto* const rect = std::get_if<scene::Light::Rect>(&light.shape)) {
    texture = rect->texture;
  } else if (const auto* const dome =
                 std::get_if<scene::Light::Dome>(&light.shape)) {
    texture = dome->texture;
  }
  if (!texture.has_value()) {
    return {};
  }
  return {std::move(*texture)};
}

// Why the devices do not sample the light of a shape. A shape emits from its
// surface, so a shape of no size emits nothing. The reason is empty when the
// devices sample the light.
struct NotSampled {
  // The reason, or empty when the devices sample the light.
  using Reason = std::string_view;
  // The reason for a shape whose size is `area`. A shape with a positive
  // size has no reason.
  static Reason OfArea(double area) { return area > 0.0 ? "" : "no area"; }

  // A sphere of radius 0 is a point. Its intensity is the sphere's, which is
  // 0 unless the light normalizes it
  // (include/umbra/render/backend/light/emitter.h).
  Reason operator()(const scene::Light::Sphere& sphere) const {
    if (sphere.kind == scene::SphereKind::kPoint ||
        normalization == scene::Normalization::kNormalized) {
      return "";
    }
    return sphere.radius.Value() > 0.0 ? ""
                                       : "a sphere of radius 0 that does not "
                                         "normalize";
  }
  Reason operator()(const scene::Light::Rect& rect) const {
    return OfArea(rect.width.Value() * rect.height.Value());
  }
  Reason operator()(const scene::Light::Disk& disk) const {
    return OfArea(disk.radius.Value());
  }
  Reason operator()(const scene::Light::Cylinder& cylinder) const {
    return OfArea(cylinder.length.Value() * cylinder.radius.Value());
  }
  Reason operator()(const scene::Light::Distant& /*distant*/) const {
    return "";
  }
  Reason operator()(const scene::Light::Dome& /*dome*/) const { return ""; }
  Reason operator()(const scene::Light::Portal& /*portal*/) const { return ""; }

  // Whether the light divides its emission by its size.
  scene::Normalization normalization = scene::Normalization::kUnnormalized;
};

// The texture of `light`'s shape that the emitter leaves out: a rect's or a
// dome's.
bool HasTextureLeftOut(const scene::Light& light) {
  if (const auto* const rect = std::get_if<scene::Light::Rect>(&light.shape)) {
    return rect->texture.has_value();
  }
  if (const auto* const dome = std::get_if<scene::Light::Dome>(&light.shape)) {
    return dome->texture.has_value();
  }
  return false;
}

}  // namespace

std::vector<delegate::LightNote> NotesOfSampling(const scene::Light& light) {
  std::vector<delegate::LightNote> notes;
  const std::string_view not_sampled =
      std::visit(NotSampled{.normalization = light.normalization}, light.shape);
  if (!not_sampled.empty()) {
    notes.push_back({
        .issue = delegate::LightIssue::kNotSampled,
        .detail = std::string(not_sampled),
    });
    return notes;
  }
  if (HasTextureLeftOut(light)) {
    notes.push_back(
        {.issue = delegate::LightIssue::kTextureNotSampled, .detail = {}});
  }
  if (light.ies_profile.has_value()) {
    notes.push_back({.issue = delegate::LightIssue::kIesSpread, .detail = {}});
  }
  return notes;
}

void Lights::Release(const HeldLight& held) {
  textures_->Unread(held.textures);
  changes_->RemoveLight(held.id);
}

void Lights::Count(const pxr::SdfPath& path, const delegate::LightPrim& light) {
  if (light.state() == delegate::LightState::kUnsupported) {
    unsupported_[light.unsupported_type()].Add(path);
  }
  if (!IsCommitted(path, light)) {
    if (light.IsPortal() && light.IsPlaced()) {
      unguided_.Add(path);
    }
    return;
  }
  motion_->Add(path, light.motion_outcome());
  // A light that did not sync was counted when it last synced. Its notes
  // were reported then.
  if (!light.IsChanged()) {
    return;
  }
  if (light.fatal().has_value() && !fatal_.has_value()) {
    fatal_ = light.fatal();
  }
  for (const delegate::LightNote& note : light.notes()) {
    issues_[note.issue].Add(path, note.detail);
  }
  for (const delegate::LightNote& note : NotesOfSampling(light.light())) {
    issues_[note.issue].Add(path, note.detail);
  }
}

void Lights::AssignPortals(const pxr::SdfPath& path,
                           delegate::LightPrim& light) {
  std::vector<contract::prim::LightId> ids;
  std::optional<pxr::SdfPath> ignored;
  for (const pxr::SdfPath& target : light.portals()) {
    const auto portal = prims_->lights.find(target);
    if (portal == prims_->lights.end() || !portal->second->IsPortal()) {
      ignored = ignored.value_or(target);
      continue;
    }
    // Only a committed portal has an id. CommitAll committed the portals
    // first.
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

void Lights::Commit(const pxr::SdfPath& path, delegate::LightPrim& light) {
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

void Lights::RemoveGone(const delegate::SyncedPrims& prims) {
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
  if (!unguided_.IsEmpty()) {
    warnings.Warn(std::format(
        "{} {} in no rendered dome light's portals; left out ({})",
        unguided_.count(),
        base::diagnostic::Plural(unguided_.count().Value(), "PortalLight is",
                                 "PortalLights are"),
        unguided_.First()));
  }
  if (!not_portals_.IsEmpty()) {
    warnings.Warn(std::format(
        "{} {} a prim that is not a PortalLight as a portal; ignored ({}: {})",
        not_portals_.count(),
        base::diagnostic::Plural(not_portals_.count().Value(),
                                 "dome light targets", "dome lights target"),
        not_portals_.First(), not_portals_.detail()));
  }
}

void ReportLightLinking(const delegate::SyncedPrims& prims,
                        Warnings& warnings) {
  Tally linked;
  for (const auto& [path, light] : prims.lights) {
    if (light->IsChanged() &&
        light->linking() == delegate::LightLinking::kLinked) {
      linked.Add(path);
    }
  }
  if (!linked.IsEmpty()) {
    warnings.Warn(std::format(
        "{} {} geometry, which umbra does not: every light lights everything "
        "({})",
        linked.count(),
        base::diagnostic::Plural(linked.count().Value(), "light links",
                                 "lights link"),
        linked.First()));
  }
}

}  // namespace umbra::render::frontend::commit
