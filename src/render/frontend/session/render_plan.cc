// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render plan of a stage is read, before the stage is loaded.
// include/umbra/render/frontend/session/session.h says what a render plan is
// for.
//
// The reading is quick for two reasons. It opens the stage without its
// payloads, the parts that a program may leave out. They may hold most of a
// large scene (include/umbra/base/bridge/usd/stage.h). And it builds nothing of
// Hydra, so it converts no prim.
//
// 1. FindRenderSettings opens the stage without its payloads, and finds
//    the RenderSettings prim by its name.
// 2. ReadRenderPlan opens the stage without its payloads again.
// 3. The settings, their products and their vars may lie in a payload. So
//    ReadRenderPlan loads each of these prims alone, without the prims below
//    it, before it reads it.
// 4. It reads the products' names and vars through UsdRender, OpenUSD's schema
//    of render settings, and the stage's time codes.

#include <pxr/base/tf/token.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdRender/product.h>
#include <pxr/usd/usdRender/settings.h>
#include <pxr/usd/usdRender/var.h>

#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "settings_path.h"
#include "umbra/base/bridge/usd/render_settings.h"
#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/bridge/usd/stage.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/render/frontend/commit/commit_products.h"
#include "umbra/render/frontend/delegate/edge.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra::render::frontend::session {

namespace pxr = PXR_NS;

namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The time codes `stage` spans: see RenderPlan::time_codes.
std::optional<TimeCodes> TimeCodesOf(const pxr::UsdStage& stage) {
  return base::bridge::usd::TimeCodesOf(stage).transform(
      [](base::bridge::usd::TimeCodes codes) {
        return TimeCodes{.start = codes.start, .end = codes.end};
      });
}

// The orderedVars of `product`, each with its source as the render reads
// it. A var without a sourceName is the quantity it is named after. Each
// var's prim is loaded first, without its descendants, in case a payload
// holds it.
std::vector<PlannedVar> PlannedVars(pxr::UsdStage& stage,
                                    const pxr::UsdRenderProduct& product) {
  pxr::SdfPathVector targets;
  product.GetOrderedVarsRel().GetForwardedTargets(&targets);
  std::vector<PlannedVar> vars;
  vars.reserve(targets.size());
  for (const pxr::SdfPath& target : targets) {
    stage.Load(target, pxr::UsdLoadWithoutDescendants);
    const pxr::UsdRenderVar var(stage.GetPrimAtPath(target));
    std::string source_name;
    var.GetSourceNameAttr().Get(&source_name);
    pxr::TfToken source_type;
    var.GetSourceTypeAttr().Get(&source_type);
    std::string name = target.GetName();
    const auto source =
        commit::SourceOf(source_type, source_name.empty() ? name : source_name);
    vars.push_back({.name = std::move(name), .source = source});
  }
  return vars;
}

// Each product `settings` renders, in its order, with its vars. The
// productName is as authored, with its frame tokens unexpanded. Each
// product's prim is loaded first, without its descendants, in case a
// payload holds it.
std::vector<PlannedProduct> PlannedProducts(
    pxr::UsdStage& stage, const pxr::UsdRenderSettings& settings) {
  pxr::SdfPathVector targets;
  settings.GetProductsRel().GetForwardedTargets(&targets);
  std::vector<PlannedProduct> products;
  products.reserve(targets.size());
  for (const pxr::SdfPath& target : targets) {
    stage.Load(target, pxr::UsdLoadWithoutDescendants);
    const pxr::UsdRenderProduct product(stage.GetPrimAtPath(target));
    pxr::TfToken name;
    product.GetProductNameAttr().Get(&name);
    products.push_back({
        .path = target.GetString(),
        .name = name.GetString(),
        .vars = PlannedVars(stage, product),
    });
  }
  return products;
}

// See FindRenderSettings.
std::expected<ChosenSettings, Error> FindRenderSettingsOf(
    std::string_view path, std::string_view name) {
  const auto stage = base::bridge::usd::OpenStage(
      std::string(path), base::bridge::usd::Payloads::kUnloaded);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  // A name that chooses no prim is the user's error: the inner one.
  return ChosenSettings(
      SettingsPathNamed(**stage, name).transform([](const pxr::SdfPath& found) {
        return found.GetString();
      }));
}

// See ReadRenderPlan.
std::expected<RenderPlan, Error> ReadRenderPlanOf(
    std::string_view path, std::string_view settings_path) {
  const auto stage = base::bridge::usd::OpenStage(
      std::string(path), base::bridge::usd::Payloads::kUnloaded);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const pxr::SdfPath settings(std::string{settings_path});
  // A payload may hold the settings, so their prim is loaded alone.
  (*stage)->Load(settings, pxr::UsdLoadWithoutDescendants);
  const pxr::UsdRenderSettings prim =
      pxr::UsdRenderSettings::Get(*stage, settings);
  if (!prim) {
    return std::unexpected(
        Error(ErrorCode::kNotFound,
              std::format("no RenderSettings prim at {}", settings_path)));
  }
  return RenderPlan{
      .settings = settings.GetName(),
      .settings_path = settings.GetString(),
      .products = PlannedProducts(**stage, prim),
      .time_codes = TimeCodesOf(**stage),
  };
}

// See ReadPlannedSettings.
std::expected<std::vector<base::bridge::usd::SettingsPrim>, Error>
ReadPlannedSettingsOf(
    std::string_view path, std::string_view settings_path,
    std::span<const std::optional<base::quantity::TimeCode>> time_codes) {
  const auto stage = base::bridge::usd::OpenStage(
      std::string(path), base::bridge::usd::Payloads::kUnloaded);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const pxr::SdfPath settings(std::string{settings_path});
  (*stage)->Load(settings, pxr::UsdLoadWithoutDescendants);
  const pxr::UsdRenderSettings prim =
      pxr::UsdRenderSettings::Get(*stage, settings);
  if (!prim) {
    return std::unexpected(
        Error(ErrorCode::kNotFound,
              std::format("no RenderSettings prim at {}", settings_path)));
  }
  // PlannedProducts loads the prims of the products and of their vars.
  static_cast<void>(PlannedProducts(**stage, prim));
  std::vector<base::bridge::usd::SettingsPrim> read;
  read.reserve(time_codes.size());
  for (const std::optional<base::quantity::TimeCode>& time_code : time_codes) {
    auto one = base::bridge::usd::ReadRenderSettings(
        **stage, settings_path, time_code,
        {
            .samples = contract::product::kSamplesPerPixelName,
            .guiding = contract::product::kPathGuidingName,
            .image_tile_order = {},
        });
    if (!one.has_value()) {
      return std::unexpected(one.error());
    }
    read.push_back(*std::move(one));
  }
  return read;
}

}  // namespace

std::expected<ChosenSettings, Error> FindRenderSettings(std::string_view path,
                                                        std::string_view name) {
  return delegate::AtEdge("OpenUSD",
                          [&] { return FindRenderSettingsOf(path, name); });
}

std::expected<RenderPlan, Error> ReadRenderPlan(
    std::string_view path, std::string_view settings_path) {
  return delegate::AtEdge(
      "OpenUSD", [&] { return ReadRenderPlanOf(path, settings_path); });
}

std::expected<std::vector<base::bridge::usd::SettingsPrim>, Error>
ReadPlannedSettings(
    std::string_view path, std::string_view settings_path,
    std::span<const std::optional<base::quantity::TimeCode>> time_codes) {
  return delegate::AtEdge("OpenUSD", [&] {
    return ReadPlannedSettingsOf(path, settings_path, time_codes);
  });
}

}  // namespace umbra::render::frontend::session
