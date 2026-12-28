// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a Scene holds OpenUSD's stage. The stage sits behind a pointer to a
// struct that only this file defines. So the header names no OpenUSD type.
// Each method calls the bridge's own function on the stage it holds.

#include "umbra/base/bridge/usd/scene.h"

#include <pxr/pxr.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/stage.h>

#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/usd/render_settings.h"
#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/bridge/usd/stage.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"

namespace umbra::base::bridge::usd {

// The OpenUSD side of a Scene.
struct Scene::Held {
  // The open stage, counted by reference. The stage closes when its last
  // reference goes.
  PXR_NS::UsdStageRefPtr stage;
};

std::expected<Scene, core::Error> Scene::Open(const std::string& path) {
  auto stage = OpenStage(path);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  return Scene(std::make_unique<Held>(Held{.stage = *std::move(stage)}));
}

Scene::Scene(std::unique_ptr<Held> held) : held_(std::move(held)) {}
Scene::Scene(Scene&&) noexcept = default;
Scene& Scene::operator=(Scene&&) noexcept = default;
Scene::~Scene() = default;

std::expected<std::optional<std::string>, core::Error> Scene::SettingsPath(
    std::string_view given) const {
  return SettingsPathOf(*held_->stage, given);
}

std::expected<SettingsPrim, core::Error> Scene::ReadSettings(
    std::string_view path, std::optional<quantity::TimeCode> time_code,
    std::string_view samples_name, std::string_view guiding_name) const {
  return ReadRenderSettings(*held_->stage, path, time_code, samples_name,
                            guiding_name);
}

quantity::TimeCodesPerSecond Scene::time_codes_per_second() const {
  return quantity::TimeCodesPerSecond(held_->stage->GetTimeCodesPerSecond());
}

std::vector<UsedLayer> Scene::UsedLayers() const {
  return UsedLayersOf(*held_->stage);
}

}  // namespace umbra::base::bridge::usd
