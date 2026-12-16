// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render settings a render uses, as the render delegate reads them from
// the stage's UsdRender prims. They give the render's camera and its render
// products. `render` owns the types of the products
// (include/umbra/render/render_product.h). The render settings stay on the
// host, where the render buffers are created and the render products
// written (docs/adr/0013-devices-render-from-their-own-memory.md).

#pragma once

#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// The types of a render product and its render vars, which `render` owns,
// named here as the render delegate reads them.
using device::AspectRatioConformPolicy;
using device::DepthOfField;
using device::MotionBlur;
using render::ChannelType;
using render::RenderProduct;
using render::RenderVar;
using render::RenderVarSource;

// The render settings the render uses.
struct RenderSettings {
  // The path of the settings' prim ("/Render/main").
  std::string path;
  // The camera the render sees through, by the id every device shares.
  device::CameraId camera{};
  // The render products, at least one.
  std::vector<RenderProduct> products;
};

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END
