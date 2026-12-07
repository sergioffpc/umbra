// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render settings a render uses, as the delegate reads them from the
// stage's UsdRender prims: their camera and their render products, whose
// types the render module owns (include/umbra/render/render_product.h).
// They stay on the host, where the render buffers are created and the render
// products written (docs/adr/0013-devices-render-from-their-own-memory.md).

#ifndef UMBRA_DELEGATE_RENDER_SETTINGS_H_
#define UMBRA_DELEGATE_RENDER_SETTINGS_H_

#include <string>
#include <vector>

#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// The render module's types of a render product and its vars, named here as
// the delegate reads them.
using device::AspectRatioConformPolicy;
using device::DepthOfField;
using device::MotionBlur;
using render::ChannelType;
using render::RenderProduct;
using render::RenderVar;
using render::RenderVarSource;

// The render settings the render uses.
struct RenderSettings {
  // The path of its prim ("/Render/main").
  std::string path;
  // Its camera.
  device::CameraId camera{};
  // At least one product.
  std::vector<RenderProduct> products;
};

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_RENDER_SETTINGS_H_
