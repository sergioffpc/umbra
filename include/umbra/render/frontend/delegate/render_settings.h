// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render settings a render uses, as the render delegate reads them from
// the stage's UsdRender prims. They give the render's camera and its render
// products. `product` owns the types of the products
// (include/umbra/contract/product/render_product.h). The render settings stay
// on the host, where the render buffers are created and the render products
// written (docs/adr/0013-devices-render-from-their-own-memory.md).

#pragma once

#include <string>
#include <vector>

#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::delegate {

// The types of a render product and its render vars, which `product` owns,
// named here as the render delegate reads them.
using contract::product::AspectRatioConformPolicy;
using contract::product::ChannelType;
using contract::product::DepthOfField;
using contract::product::MotionBlur;
using contract::product::RenderProduct;
using contract::product::RenderVar;
using contract::product::RenderVarSource;

// The render settings the render uses.
struct RenderSettings {
  // The path of the settings' prim ("/Render/main").
  std::string path;
  // The camera the render sees through, by the id every device shares.
  contract::prim::CameraId camera{};
  // The render products, at least one.
  std::vector<RenderProduct> products;
};

}  // namespace umbra::render::frontend::delegate

UMBRA_ASSUME_NONNULL_END
