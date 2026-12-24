// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The RenderSettings prim: what the stage says about how to render it.
//
// What the stage says. The settings of a render are part of the scene, as prims
// of USD's UsdRender. A RenderSettings prim names a camera and one or more
// products. A product is an image file to write. It has a camera, a framing
// (its resolution and the part of the view that it shows), and the render vars
// that it holds, such as color and depth.
// include/umbra/contract/product/render_vars.h explains products and vars.
//
// A product need not repeat what the settings say. If it gives no resolution,
// it takes the settings'. Hydra works this out, and hands over each product
// with its framing complete.
//
// What this prim adds. Hydra leaves out some things that umbra needs, so the
// prim reads them itself:
//
// - The settings' own framing. When the settings list no product, umbra makes
//   one image with that framing.
// - umbra:dicingRate, how finely smooth surfaces are cut into triangles
//   (include/umbra/render/frontend/subdivision/dicing.h).
// - umbra:samplesPerPixel, of the settings and of each product: how many rays
//   each pixel averages (include/umbra/render/backend/sampler/sampler.h).
// - Whether each var says itself what type of number it holds (dataType), or
//   leaves it to the default.
//
// It only describes what it read. The rules that turn the description into
// render products are in include/umbra/contract/product/settings_products.h.
// The coordinator node of a distributed render reads the settings without
// Hydra, and follows the same rules.

#pragma once

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/renderDelegate.h>
#include <pxr/imaging/hd/renderSettings.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>

#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/settings_products.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/delegate/sync_counter.h"
#include "umbra/render/frontend/subdivision/dicing.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

namespace pxr = PXR_NS;

// The framing of a flattened product, which inherits the settings'. The
// fields are as Hydra's flattening resolved them.
[[nodiscard]] contract::product::SettingsFraming FramingOf(
    const pxr::HdRenderSettings::RenderProduct& product);

// The dicing rate of subdivision surfaces, umbra:dicingRate, as a
// RenderSettings prim authors it.
struct DicingRate {
  // The rate. It is 1 pixel when the rate is not authored, or invalid.
  subdivision::Pixels<double> rate{1.0};
  // Why the rate is invalid: it is not a float or double above 0. Empty when
  // the rate is valid.
  std::string invalid;
};

// What a RenderSettings prim reads of one of its products. It holds the
// product's vars as Hydra flattened them, with what Hydra does not give, and
// the product's namespaced samples per pixel.
struct ProductAttributes {
  // The product's own umbra:samplesPerPixel, which takes precedence over
  // the settings'.
  contract::product::AuthoredSamples samples_per_pixel;
  // The product's vars, in order. Each says whether its prim authors its
  // dataType, which Hydra does not tell. An unauthored color3f, the
  // schema's fallback, gives half channels.
  std::vector<contract::product::VarDescription> vars;
};

// A RenderSettings prim, synced. It holds Hydra's flattened products, the
// attributes they inherit and the dicing rate. It also holds umbra's
// attributes that the prim and its products author.
class RenderSettingsPrim final : public pxr::HdRenderSettings {
 public:
  // Counts its sync into `counter`, unless it is a fallback prim. `stage` is
  // the stage Hydra syncs. It tells which render vars author their
  // dataType, which Hydra does not. With no stage, no var does, and every
  // var is half.
  RenderSettingsPrim(const pxr::SdfPath& prim_id,
                     SyncCounter* UMBRA_NULLABLE counter,
                     const pxr::UsdStage* UMBRA_NULLABLE stage);

  // See framing_. It holds the fallbacks before the first sync.
  [[nodiscard]] const contract::product::SettingsFraming& framing() const
      UMBRA_LIFETIMEBOUND {
    return framing_;
  }
  // See dicing_rate_.
  [[nodiscard]] const DicingRate& dicing_rate() const UMBRA_LIFETIMEBOUND {
    return dicing_rate_;
  }
  // See samples_per_pixel_.
  [[nodiscard]] const contract::product::AuthoredSamples& samples_per_pixel()
      const UMBRA_LIFETIMEBOUND {
    return samples_per_pixel_;
  }
  // What the prim read of each of its products, those of
  // GetRenderProducts(), in order.
  [[nodiscard]] const std::vector<ProductAttributes>& product_attributes() const
      UMBRA_LIFETIMEBOUND {
    return product_attributes_;
  }
  // The camera the prim names, or an empty path for none.
  [[nodiscard]] pxr::SdfPath CameraPath() const;

 protected:
  // NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp): the
  // name of the method OpenUSD lets render settings override.
  // Reads everything this prim keeps, after HdRenderSettings has synced the
  // products, whatever the dirty bits. Counts the sync.
  void _Sync(pxr::HdSceneDelegate* scene_delegate,
             pxr::HdRenderParam* UMBRA_NULLABLE render_param,
             const pxr::HdDirtyBits* dirty_bits) override;
  // NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp)

 private:
  // What the prim counts its sync into. Null for a fallback prim, which is
  // not counted.
  SyncCounter* UMBRA_NULLABLE counter_;
  // The stage, read for the vars' authored dataType. Null for a fallback
  // prim, whose vars are all half.
  const pxr::UsdStage* UMBRA_NULLABLE stage_;
  // The prim's own framing, which its products inherit.
  contract::product::SettingsFraming framing_;
  // The prim's umbra:dicingRate.
  DicingRate dicing_rate_;
  // The prim's umbra:samplesPerPixel. A product's own overrides it.
  contract::product::AuthoredSamples samples_per_pixel_;
  // One per product of GetRenderProducts(), in order.
  std::vector<ProductAttributes> product_attributes_;
};

// `settings`, synced, described for `product` to convert into render
// products (include/umbra/contract/product/settings_products.h).
[[nodiscard]] contract::product::SettingsDescription DescriptionOf(
    const RenderSettingsPrim& settings);

// The images of the products of `settings` that see through its camera, or
// the settings' own when none does. The limit surfaces are diced for these
// images (see include/umbra/render/frontend/subdivision/dicing.h). Their data
// windows are left empty.
[[nodiscard]] std::vector<contract::product::Image> ImagesOf(
    const RenderSettingsPrim& settings);

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
