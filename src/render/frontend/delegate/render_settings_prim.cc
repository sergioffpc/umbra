// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a RenderSettings prim reads the settings.
// include/umbra/render/frontend/delegate/render_settings_prim.h says what it
// reads beside Hydra. It finds those values in the terminal scene index, which
// holds every attribute of the prim
// (src/render/frontend/delegate/scene_index.h).
//
// 1. The framing of the settings. An attribute that the scene does not give
//    keeps UsdRender's default.
// 2. umbra:dicingRate. It is a float or a double, finite and above 0. For
//    anything else, the rate is 1, with the reason.
// 3. umbra:samplesPerPixel, of the settings and of each product. It is not
//    checked here. The scene may give an int, a value of another type, or none.
// 4. The description of each var, as Hydra gives it. Hydra fills in the default
//    for a dataType that the scene does not give, so the two cases look alike.
//    The stage itself tells them apart. A color3f that the scene does not give
//    stays half, 16-bit floats.
// 5. DescriptionOf gathers all of it for `product`, which converts it into
//    render products (include/umbra/contract/product/settings_products.h).
//
// Every value is read at the frame that the scene index is set to, time 0 of
// its data source.

#include "umbra/render/frontend/delegate/render_settings_prim.h"

#include <pxr/base/gf/range2f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/dataSource.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderSettings.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdRender/var.h>
#include <pxr/usdImaging/usdImaging/usdRenderProductSchema.h>
#include <pxr/usdImaging/usdImaging/usdRenderSettingsSchema.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

#include "scene_index.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/settings_products.h"
#include "umbra/render/frontend/delegate/gf.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/subdivision/dicing.h"

namespace umbra::render::frontend::delegate {
namespace {

// A data source of a T, as UsdRender's schemas give each attribute. Null
// when the attribute has no value.
template <typename T>
using Handle = std::shared_ptr<pxr::HdTypedSampledDataSource<T>>;

// The value of `source` at the scene index's frame (shutter offset 0), or
// `fallback` when it has none.
template <typename T>
T ValueOr(const Handle<T>& source, T fallback) {
  return source != nullptr ? source->GetTypedValue(0.0F) : std::move(fallback);
}

// The settings' attributes that their products inherit, from the prim's
// UsdRender data source in the terminal scene index.
contract::product::SettingsFraming ReadSettingsFraming(
    const pxr::HdContainerDataSourceHandle& prim) {
  const pxr::UsdImagingUsdRenderSettingsSchema schema =
      pxr::UsdImagingUsdRenderSettingsSchema::GetFromParent(prim);
  contract::product::SettingsFraming base;
  if (const auto resolution = schema.GetResolution(); resolution != nullptr) {
    base.resolution =
        Components<std::int32_t, 2>(resolution->GetTypedValue(0.0F));
  }
  base.pixel_aspect_ratio =
      ValueOr(schema.GetPixelAspectRatio(), base.pixel_aspect_ratio);
  if (const auto policy = schema.GetAspectRatioConformPolicy();
      policy != nullptr) {
    base.aspect_ratio_conform_policy = policy->GetTypedValue(0.0F).GetString();
  }
  if (const auto window = schema.GetDataWindowNDC(); window != nullptr) {
    base.data_window_ndc = Components<float, 4>(window->GetTypedValue(0.0F));
  }
  if (ValueOr(schema.GetDisableMotionBlur(), false)) {
    base.motion_blur = MotionBlur::kDisabled;
  }
  if (ValueOr(schema.GetDisableDepthOfField(), false)) {
    base.depth_of_field = DepthOfField::kDisabled;
  }
  return base;
}

// The name of the dicing rate on a RenderSettings prim.
const pxr::TfToken& DicingRateName() {
  static const pxr::TfToken kName("umbra:dicingRate");
  return kName;
}

// The name of the samples per pixel on a RenderSettings or RenderProduct
// prim: contract::product::kSamplesPerPixelName, as a token.
const pxr::TfToken& SamplesPerPixelName() {
  static const pxr::TfToken kName{
      std::string(contract::product::kSamplesPerPixelName)};
  return kName;
}

// The namespaced setting `name` of `settings`, or none. `settings` is a
// prim's namespacedSettings in the terminal scene index.
pxr::HdSampledDataSourceHandle Namespaced(
    const pxr::HdContainerDataSourceHandle& settings,
    const pxr::TfToken& name) {
  return pxr::HdSampledDataSource::Cast(
      settings != nullptr ? settings->Get(name) : nullptr);
}

// umbra:dicingRate, from the prim's UsdRender data source in the terminal
// scene index.
DicingRate ReadDicingRate(const pxr::HdContainerDataSourceHandle& prim) {
  const auto source =
      Namespaced(pxr::UsdImagingUsdRenderSettingsSchema::GetFromParent(prim)
                     .GetNamespacedSettings(),
                 DicingRateName());
  if (source == nullptr) {
    return {};
  }
  const pxr::VtValue value = source->GetValue(0.0F);
  double pixels = 0.0;
  if (value.IsHolding<float>()) {
    pixels = static_cast<double>(value.UncheckedGet<float>());
  } else if (value.IsHolding<double>()) {
    pixels = value.UncheckedGet<double>();
  }
  // A value of another type leaves pixels at 0, so it is invalid too. The
  // negated comparison also rejects NaN.
  if (!(pixels > 0.0) || !std::isfinite(pixels)) {
    return {
        .rate = subdivision::Pixels<double>(1.0),
        .invalid = "umbra:dicingRate must be a float above 0",
    };
  }
  return {.rate = subdivision::Pixels<double>(pixels), .invalid = {}};
}

// A data window, in NDC, as xmin, ymin, xmax, ymax.
std::array<float, 4> DataWindow(const pxr::GfRange2f& window) {
  const std::array<float, 2> min = Components<float, 2>(window.GetMin());
  const std::array<float, 2> max = Components<float, 2>(window.GetMax());
  return {min.at(0), min.at(1), max.at(0), max.at(1)};
}

// The image of a product of `framing`, before its data window is resolved
// into pixels.
contract::product::Image FramedImage(
    const contract::product::SettingsFraming& framing) {
  return {
      .resolution = framing.resolution,
      .window = {},
      .pixel_aspect_ratio = framing.pixel_aspect_ratio,
      .aspect_ratio_conform_policy = contract::product::ConformPolicyOf(
          framing.aspect_ratio_conform_policy),
  };
}

// umbra:samplesPerPixel from `settings`, at the frame. `settings` is a
// prim's namespacedSettings in the terminal scene index.
contract::product::AuthoredSamples ReadSamplesPerPixel(
    const pxr::HdContainerDataSourceHandle& settings) {
  const auto source = Namespaced(settings, SamplesPerPixelName());
  if (source == nullptr) {
    return {};
  }
  const pxr::VtValue value = source->GetValue(0.0F);
  // An attribute declared but holding no value is not authored.
  if (value.IsEmpty()) {
    return {};
  }
  if (!value.IsHolding<int>()) {
    return {
        .authored = contract::product::SamplesAuthored::kOtherType,
        .value = 0,
    };
  }
  return {
      .authored = contract::product::SamplesAuthored::kInt,
      .value = value.UncheckedGet<int>(),
  };
}

// The description of `var`, as Hydra flattened it. Whether its prim authors
// its dataType is read from `stage`, as Hydra does not tell.
contract::product::VarDescription DescriptionOf(
    const pxr::HdRenderSettings::RenderProduct::RenderVar& var,
    const pxr::UsdStage* UMBRA_NULLABLE stage) {
  const bool authored =
      stage != nullptr && pxr::UsdRenderVar(stage->GetPrimAtPath(var.varPath))
                              .GetDataTypeAttr()
                              .HasAuthoredValue();
  return {
      .name = var.varPath.GetName(),
      .source_type = var.sourceType.GetString(),
      .source_name = var.sourceName,
      .data_type = var.dataType.GetString(),
      .data_type_authored = authored ? contract::product::DataTypeAuthored::kYes
                                     : contract::product::DataTypeAuthored::kNo,
  };
}

// What the settings read of `product`. `prim`, the product's prim in the
// terminal scene index, authors its samples per pixel.
ProductAttributes ReadProductAttributes(
    const pxr::HdRenderSettings::RenderProduct& product,
    const pxr::HdContainerDataSourceHandle& prim,
    const pxr::UsdStage* UMBRA_NULLABLE stage) {
  ProductAttributes attributes{
      .samples_per_pixel = ReadSamplesPerPixel(
          pxr::UsdImagingUsdRenderProductSchema::GetFromParent(prim)
              .GetNamespacedSettings()),
      .vars = {},
  };
  attributes.vars.reserve(product.renderVars.size());
  for (const pxr::HdRenderSettings::RenderProduct::RenderVar& var :
       product.renderVars) {
    attributes.vars.push_back(DescriptionOf(var, stage));
  }
  return attributes;
}

}  // namespace

contract::product::SettingsFraming FramingOf(
    const pxr::HdRenderSettings::RenderProduct& product) {
  return {
      .resolution = Components<std::int32_t, 2>(product.resolution),
      .pixel_aspect_ratio = product.pixelAspectRatio,
      .aspect_ratio_conform_policy =
          product.aspectRatioConformPolicy.GetString(),
      .data_window_ndc = DataWindow(product.dataWindowNDC),
      .motion_blur = product.disableMotionBlur ? MotionBlur::kDisabled
                                               : MotionBlur::kEnabled,
      .depth_of_field = product.disableDepthOfField ? DepthOfField::kDisabled
                                                    : DepthOfField::kEnabled,
  };
}

RenderSettingsPrim::RenderSettingsPrim(
    const pxr::SdfPath& prim_id, SyncCounter* UMBRA_NULLABLE counter,
    const pxr::UsdStage* UMBRA_NULLABLE stage)
    : pxr::HdRenderSettings(prim_id), counter_(counter), stage_(stage) {}

void RenderSettingsPrim::_Sync(
    pxr::HdSceneDelegate* scene_delegate,
    pxr::HdRenderParam* UMBRA_NULLABLE /*render_param*/,
    const pxr::HdDirtyBits* /*dirty_bits*/) {
  const SyncTimer timer(counter_, contract::metric::PrimType::kSettings);
  const pxr::HdContainerDataSourceHandle prim =
      PrimDataSource(*scene_delegate, GetId());
  framing_ = ReadSettingsFraming(prim);
  dicing_rate_ = ReadDicingRate(prim);
  samples_per_pixel_ = ReadSamplesPerPixel(
      pxr::UsdImagingUsdRenderSettingsSchema::GetFromParent(prim)
          .GetNamespacedSettings());
  product_attributes_.clear();
  product_attributes_.reserve(GetRenderProducts().size());
  for (const pxr::HdRenderSettings::RenderProduct& product :
       GetRenderProducts()) {
    product_attributes_.push_back(ReadProductAttributes(
        product, PrimDataSource(*scene_delegate, product.productPath), stage_));
  }
  CountSync(counter_, GetId());
}

pxr::SdfPath RenderSettingsPrim::CameraPath() const {
  const pxr::VtValue& camera = GetCamera();
  return camera.IsHolding<pxr::SdfPath>() ? camera.UncheckedGet<pxr::SdfPath>()
                                          : pxr::SdfPath();
}

contract::product::SettingsDescription DescriptionOf(
    const RenderSettingsPrim& settings) {
  contract::product::SettingsDescription description{
      .path = settings.GetId().GetString(),
      .camera = settings.CameraPath().GetString(),
      .framing = settings.framing(),
      .samples_per_pixel = settings.samples_per_pixel(),
      .products = {},
  };
  description.products.reserve(settings.GetRenderProducts().size());
  for (const auto& [product, attributes] : std::views::zip(
           settings.GetRenderProducts(), settings.product_attributes())) {
    description.products.push_back({
        .path = product.productPath.GetString(),
        .name = product.name.GetString(),
        .camera = product.cameraPath.GetString(),
        .framing = FramingOf(product),
        .samples_per_pixel = attributes.samples_per_pixel,
        .vars = attributes.vars,
    });
  }
  return description;
}

std::vector<contract::product::Image> ImagesOf(
    const RenderSettingsPrim& settings) {
  std::vector<contract::product::Image> images;
  for (const pxr::HdRenderSettings::RenderProduct& product :
       settings.GetRenderProducts()) {
    if (product.cameraPath == settings.CameraPath()) {
      images.push_back(FramedImage(FramingOf(product)));
    }
  }
  if (images.empty()) {
    images.push_back(FramedImage(settings.framing()));
  }
  return images;
}

}  // namespace umbra::render::frontend::delegate
