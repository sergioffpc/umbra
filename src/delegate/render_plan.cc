// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the render plan of a stage is read from its layers, before the stage
// is loaded and without Hydra. The contract is ReadRenderPlan's, in
// include/umbra/delegate/session.h.
//
// 1. ReadRenderPlan opens the stage without its payloads.
// 2. It finds the RenderSettings prim.
// 3. It loads the settings' prim and its products' prims alone, in case
//    payloads hold them.
// 4. It reads the products' names through UsdRender, and the stage's time
//    codes. Nothing of Hydra is involved.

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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "commit_products.h"
#include "edge.h"
#include "settings_path.h"
#include "umbra/core/error.h"
#include "umbra/delegate/session.h"
#include "umbra/ext/usd/render_settings.h"
#include "umbra/ext/usd/settings_prim.h"
#include "umbra/ext/usd/stage.h"

namespace umbra::delegate {

namespace pxr = PXR_NS;

namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The time codes `stage` spans: see RenderPlan::time_codes.
std::optional<TimeCodes> TimeCodesOf(const pxr::UsdStage& stage) {
  return ext::usd::TimeCodesOf(stage).transform([](ext::usd::TimeCodes codes) {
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
    const auto source = internal::SourceOf(
        source_type, source_name.empty() ? name : source_name);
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

// See delegate::ReadRenderPlan.
std::expected<RenderPlan, Error> ReadRenderPlanOf(std::string_view path,
                                                  std::string_view settings) {
  const auto stage =
      ext::usd::OpenStage(std::string(path), ext::usd::Payloads::kUnloaded);
  if (!stage.has_value()) {
    return std::unexpected(stage.error());
  }
  const auto settings_path = internal::SettingsPath(**stage, settings);
  if (!settings_path.has_value()) {
    return std::unexpected(settings_path.error());
  }
  // A payload may hold the settings, so their prim is loaded alone.
  (*stage)->Load(*settings_path, pxr::UsdLoadWithoutDescendants);
  const pxr::UsdRenderSettings prim =
      pxr::UsdRenderSettings::Get(*stage, *settings_path);
  if (!prim) {
    return std::unexpected(
        Error(ErrorCode::kNotFound, std::format("no RenderSettings prim at {}",
                                                settings_path->GetString())));
  }
  return RenderPlan{
      .settings = settings_path->GetName(),
      .settings_path = settings_path->GetString(),
      .products = PlannedProducts(**stage, prim),
      .time_codes = TimeCodesOf(**stage),
  };
}

}  // namespace

std::expected<RenderPlan, Error> ReadRenderPlan(std::string_view path,
                                                std::string_view settings) {
  return internal::AtEdge("OpenUSD",
                          [&] { return ReadRenderPlanOf(path, settings); });
}

}  // namespace umbra::delegate
