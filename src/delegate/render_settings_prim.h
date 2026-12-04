// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A RenderSettings prim, as Hydra gives it, synced: the attributes its
// products inherit, as UsdRender resolves them, its dicing rate, the samples
// per pixel it and its products author, the channel type of each of their
// vars, and the images of the products that see through its camera.
//
// UsdRender describes a render on the stage: a RenderSettings prim names
// its camera and its products, each product its file, camera, framing and
// render vars, and a product inherits each framing attribute it does not
// author from the settings. Hydra flattens that inheritance for the
// products it lists; this prim reads, beside them, what Hydra does not
// give: the settings' own framing, used by the product implied when they
// list none, and umbra's namespaced attributes. Render products and render
// vars are explained in include/umbra/render/render_vars.h; the dicing rate, in
// src/delegate/dicing.h; the samples per pixel, as the N of a pixel's
// Monte Carlo estimate, in include/umbra/device/sampler.h.

#ifndef UMBRA_DELEGATE_RENDER_SETTINGS_PRIM_H_
#define UMBRA_DELEGATE_RENDER_SETTINGS_PRIM_H_

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderSettings.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "sync_counter.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

namespace pxr = PXR_NS;

// The attributes of a RenderSettings prim that its products inherit, as
// UsdRender resolves them (with the schema's fallbacks): the implicit
// product of settings without products takes them.
// Each field is that of RenderProduct of the same name.
struct SettingsBase {
  // In pixels, width then height; 2048 × 1080 is UsdRender's fallback.
  std::array<std::int32_t, 2> resolution{2048, 1080};
  float pixel_aspect_ratio = 1.0F;
  // The token as authored, empty when it is not: ConformPolicy reads it.
  pxr::TfToken aspect_ratio_conform_policy;
  // xmin, ymin, xmax, ymax in NDC; the whole aperture by default.
  std::array<float, 4> data_window_ndc{0.0F, 0.0F, 1.0F, 1.0F};
  MotionBlur motion_blur = MotionBlur::kEnabled;
  DepthOfField depth_of_field = DepthOfField::kEnabled;
};

// The policy of a conformPolicy token: expandAperture, the fallback, for an
// unknown one.
[[nodiscard]] AspectRatioConformPolicy ConformPolicy(const pxr::TfToken& token);

// The framing of a flattened product, which inherits the settings': its
// fields as Hydra's flattening resolved them.
[[nodiscard]] SettingsBase ProductBase(
    const pxr::HdRenderSettings::RenderProduct& product);

// The dicing rate of subdivision surfaces, umbra:dicingRate, as a
// RenderSettings prim authors it.
struct DicingRate {
  // In pixels: 1 when it is not authored, or invalid.
  double pixels = 1.0;
  // Why it is invalid: it is not a float or double above 0. Empty when it
  // is valid.
  std::string invalid;
};

// Whether the samples per pixel a prim authors are valid: kInvalid when
// authored, but not an int above 0.
enum class SamplesValidity : std::uint8_t {
  // Not authored, or an int above 0.
  kValid,
  // Authored, but not an int above 0: the commit fails the render.
  kInvalid,
};

// The samples per pixel, umbra:samplesPerPixel, as a RenderSettings or
// RenderProduct prim authors it.
struct AuthoredSamples {
  // None when it is not authored, or invalid.
  std::optional<std::uint32_t> samples;
  // Whether what is authored is usable.
  SamplesValidity validity = SamplesValidity::kValid;
};

// What a RenderSettings prim reads of one of its products besides Hydra's
// flattened product.
struct ProductAttributes {
  // The product's own umbra:samplesPerPixel, which takes precedence over
  // the settings'.
  AuthoredSamples samples_per_pixel;
  // The channel type of each of its vars, in order: half, unless the var's
  // prim authors a dataType of more precision (float3, color3f, double),
  // which gets float. The schema's fallback, color3f, is not authored: it
  // gives half.
  std::vector<ChannelType> var_types;
};

// A RenderSettings prim, synced: Hydra's flattened products, the attributes
// they inherit, the dicing rate, and what it and its products author of
// umbra's.
class RenderSettingsPrim final : public pxr::HdRenderSettings {
 public:
  // Counts its sync into `counter`, unless it is a fallback prim. `stage`,
  // the stage Hydra syncs, tells which render vars author their dataType,
  // which Hydra does not: with none, every var is half.
  RenderSettingsPrim(const pxr::SdfPath& prim_id,
                     SyncCounter* UMBRA_NULLABLE counter,
                     const pxr::UsdStage* UMBRA_NULLABLE stage);

  // See base_; the fallbacks before the first sync.
  [[nodiscard]] const SettingsBase& base() const UMBRA_LIFETIMEBOUND {
    return base_;
  }
  // See dicing_rate_.
  [[nodiscard]] const DicingRate& dicing_rate() const UMBRA_LIFETIMEBOUND {
    return dicing_rate_;
  }
  // See samples_per_pixel_.
  [[nodiscard]] const AuthoredSamples& samples_per_pixel() const
      UMBRA_LIFETIMEBOUND {
    return samples_per_pixel_;
  }
  // What it read of each of its products, those of GetRenderProducts(), in
  // order.
  [[nodiscard]] const std::vector<ProductAttributes>& product_attributes() const
      UMBRA_LIFETIMEBOUND {
    return product_attributes_;
  }
  // The camera it names, an empty path for none.
  [[nodiscard]] pxr::SdfPath CameraPath() const;

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // name of the method OpenUSD lets render settings override.
  // Reads, after HdRenderSettings has synced the products, everything this
  // prim keeps, whatever the dirty bits, and counts its sync.
  void _Sync(pxr::HdSceneDelegate* scene_delegate,
             pxr::HdRenderParam* UMBRA_NULLABLE render_param,
             const pxr::HdDirtyBits* dirty_bits) override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // What it counts its sync into; null for a fallback prim, not counted.
  SyncCounter* UMBRA_NULLABLE counter_;
  // The stage, read for the vars' authored dataType; null for a fallback
  // prim, whose vars are all half.
  const pxr::UsdStage* UMBRA_NULLABLE stage_;
  // Its own framing, which its products inherit.
  SettingsBase base_;
  // Its umbra:dicingRate.
  DicingRate dicing_rate_;
  // Its umbra:samplesPerPixel, which a product's own overrides.
  AuthoredSamples samples_per_pixel_;
  // One per product of GetRenderProducts(), in order.
  std::vector<ProductAttributes> product_attributes_;
};

// The images of the products of `settings` that see through its camera,
// or the settings' own when none does: those the limit surfaces are diced
// for (see src/delegate/dicing.h). Their data windows are left empty.
[[nodiscard]] std::vector<device::Image> ImagesOf(
    const RenderSettingsPrim& settings);

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_RENDER_SETTINGS_PRIM_H_
