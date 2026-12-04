// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render products of the render settings a commit commits, as the
// render writes them: each product's file, its framing, its render vars and
// its samples per pixel, which stay on the host and reach the devices as
// frame parameters, not in the change set.
//
// A product frames the image through its camera: its resolution and
// dataWindowNDC give the pixels it renders, and its pixel aspect ratio and
// conform policy fit the camera's aperture to the image. See
// include/umbra/device/image.h. Its worldToCamera and worldToNDC, which
// the file records, come from the camera model; see
// include/umbra/device/camera_rays.h. What each render var holds is in
// include/umbra/render/render_vars.h.

#ifndef UMBRA_DELEGATE_COMMIT_PRODUCTS_H_
#define UMBRA_DELEGATE_COMMIT_PRODUCTS_H_

#include <pxr/base/tf/token.h>
#include <pxr/imaging/hd/renderSettings.h>
#include <pxr/pxr.h>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "commit.h"
#include "commit_cameras.h"
#include "commit_warnings.h"
#include "hydra.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate::internal {

// The quantity of a var of `source_type` whose source is `source_name`, or
// none when umbra has no such var: an lpe or primvar var, unchecked, or a
// raw var umbra knows. An intrinsic var, which UsdRender leaves
// unimplemented, has none.
[[nodiscard]] std::optional<RenderVarSource> SourceOf(
    const pxr::TfToken& source_type, std::string_view source_name);

// Converts the products of the render settings, as the render writes them,
// and tallies their vars that umbra does not render.
class ProductConverter {
 public:
  ProductConverter(const CommitInputs& inputs UMBRA_LIFETIMEBOUND,
                   Cameras& cameras UMBRA_LIFETIMEBOUND)
      : inputs_(&inputs), cameras_(&cameras) {}

  // The products of `settings`, or their implicit one, of one color var,
  // seen through `camera`, the settings' camera: each with its file
  // prepared, when this process writes it, its framing, its vars and its
  // samples per pixel, as the settings read them, and its camera's transforms
  // at the frame, its camera given an id by the cameras. The vars umbra does
  // not render are left out, and the lpe and primvar vars rendered as 0. Fails
  // with kInvalidArgument when a product has no orderedVars, no camera or one
  // that is not a Camera, no var umbra renders, a data window that holds no
  // pixel, a file that is not .exr, or an umbra:samplesPerPixel, its own or the
  // settings', that is not an int above 0; kUnavailable when a file cannot be
  // written.
  [[nodiscard]] std::expected<std::vector<RenderProduct>, core::Error> Products(
      const RenderSettingsPrim& settings, device::CameraId camera);

  // "warning: usd: 3 render vars not supported (primId, first in
  // /Render/beauty); left out", and one of the vars rendered as 0.
  void Report(Warnings& warnings) const;

 private:
  // The product `product` converts into, with what the settings read of it,
  // `attributes`, and their own samples per pixel, `settings_samples`.
  [[nodiscard]] std::expected<RenderProduct, core::Error> Convert(
      const pxr::HdRenderSettings::RenderProduct& product,
      const ProductAttributes& attributes,
      const AuthoredSamples& settings_samples);
  // Prepares `file` for writing, as render::PrepareOutput does, when this
  // process writes the products; checks nothing otherwise.
  [[nodiscard]] std::expected<void, core::Error> Prepare(
      const std::string& file) const;
  // The product of `settings` without products: one color var.
  [[nodiscard]] std::expected<RenderProduct, core::Error> Implicit(
      const RenderSettingsPrim& settings, device::CameraId camera);

  // The settings' path, the scene's file and the frame, for file names and
  // messages.
  const CommitInputs* inputs_;
  // The cameras, which index each product's camera.
  Cameras* cameras_;
  // The vars left out, counted by product with their source's name.
  Tally unsupported_;
  // The lpe and primvar vars, which every device leaves at 0.
  Tally zero_;
};

}  // namespace umbra::delegate::internal

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DELEGATE_COMMIT_PRODUCTS_H_
