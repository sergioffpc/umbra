// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The image a render product holds, as its render settings frame it. This
// file gives the image's resolution, the pixels of its data window, and the
// quantities its render vars hold. It also says how the camera's aperture
// is conformed to the image when their aspect ratios differ, as UsdRender
// defines it.
//
// Pixel coordinates. An image of resolution R_w × R_h pixels is a grid on
// the film. The grid is numbered from the top left, x to the right and y
// down, as in an OpenEXR file. Pixel (i, j), at column i and row j, covers
// the square [i, i + 1) × [j, j + 1) in continuous pixel coordinates. Its
// center is (i + 1/2, j + 1/2). A sample with no filter offset sees that
// point (see include/umbra/render/backend/camera/camera_rays.h).
//
// NDC. Normalized device coordinates place a point of the film by the
// fraction of the image's width and height it lies at, whatever the
// resolution. UsdRender's NDC runs from (0, 0) at the bottom left of the
// image to (1, 1) at its top right. So y is flipped from pixel coordinates:
//
//   u = x / R_w,   v = 1 − y / R_h
//
// with (x, y) in pixel coordinates. For example, on an 8 × 4 image, the
// pixel center (0.5, 0.5) lies at u = 1/16 and v = 7/8. OpenEXR's
// worldToNDC, which a render product's file carries, uses another NDC. That
// NDC has (0, 0) at the top left and y down. CameraToNdc gives it (see
// include/umbra/render/backend/camera/camera_rays.h).
//
// The data window. A product need not render every pixel of its image. Its
// render settings give a dataWindowNDC, a rectangle in UsdRender's NDC. The
// product renders the pixels whose centers lie in it, edges included.
// - A window within [0, 1]² crops the image.
// - A window beyond [0, 1]² overscans. It renders pixels outside the image,
//   at negative coordinates or at and beyond the resolution. A later step,
//   such as a lens distortion or a blur, may need them.
// The film and the render buffers cover the data window alone (see
// include/umbra/contract/film/film_layout.h).
//
// Aspect ratio conform. The camera's aperture is a_w × a_h in meters, with
// the aspect ratio α_a = a_w / a_h. The image has the aspect ratio
//
//   α_i = R_w · r / R_h
//
// with r the pixel aspect ratio, a pixel's width over its height. When α_a
// and α_i differ, the camera cannot show its aperture exactly on the image.
// The policy picks what gives way:
//
// - Expand: the aperture grows in one dimension until α_a = α_i. It shows
//   all it did and more. When the image is wider (α_i > α_a), the width
//   becomes a_h · α_i. When the image is taller, the height becomes
//   a_w / α_i.
// - Crop: the aperture shrinks in one dimension, so it shows less. When the
//   image is wider, the height becomes a_w / α_i. When the image is taller,
//   the width becomes a_h · α_i.
// - Adjust width: the width becomes a_h · α_i, whichever is wider.
// - Adjust height: the height becomes a_w / α_i.
// - Adjust pixel aspect ratio: the aperture is kept. The pixels change shape
//   to fit it, r = α_a · R_h / R_w.
//
// The aperture's offset is not conformed. It shifts the conformed
// aperture's center as it shifted the original's.

#pragma once

#include <array>
#include <cstdint>

#include "umbra/base/core/safety.h"
#include "umbra/base/core/single_source.h"
#include "umbra/base/math/plane.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// How the aspect ratio of the aperture is conformed to that of the image
// when they differ, as UsdRender defines it.
enum class AspectRatioConformPolicy : std::uint8_t {
  // The aperture grows in width or in height until it matches. The image
  // shows everything the aperture did, and more on two sides.
  kExpandAperture,
  // The aperture shrinks in width or in height until it matches. The image
  // shows part of what the aperture did, and fills the frame with it.
  kCropAperture,
  // The aperture's width changes to match.
  kAdjustApertureWidth,
  // The aperture's height changes to match.
  kAdjustApertureHeight,
  // The aperture is kept, and the pixels' aspect ratio changes to match.
  kAdjustPixelAspectRatio,
};

// The quantity a render var of a product holds per pixel. Each value is
// the mean of the pixel's samples. include/umbra/contract/product/render_vars.h
// explains render vars and render products.
enum class VarSource : std::uint8_t {
  // The radiance reaching the film, as the observer sees it, in CIE XYZ
  // (include/umbra/base/colorimetry/colorimetry.h). Radiance is the flux a ray
  // carries per unit projected area and solid angle, in W/(m²·sr) (see
  // include/umbra/render/frontend/delegate/light.h). An alpha follows: the
  // pixel's coverage.
  kColor,
  // The distance along the camera ray to the first hit, in meters.
  kDepth,
  // The geometric normal of the first hit, in world space, facing the ray.
  kNormal,
  // The diffuse reflectance of the first hit, from 0 to 1 per channel: its
  // base color (include/umbra/render/backend/material/base_color.h). The
  // denoiser reads it.
  kAlbedo,
};

// How a render var's plane of a film folds with the same plane of another
// film of the product, pixel by pixel.
// include/umbra/contract/film/film_layout.h owns the folds and explains each
// kind.
enum class FoldKind : std::uint8_t {
  // Each float is a running mean, and folds alone.
  kMean,
  // A pixel's floats are K ranked entries, and fold together. No film
  // holds a plane of this kind.
  kRankedEntries,
};

// Whether a render product integrates over the shutter, or renders the
// frame's instant. include/umbra/render/frontend/delegate/motion.h explains
// motion blur.
enum class MotionBlur : std::uint8_t {
  // Each camera ray is cast at a time drawn within the shutter. What moves
  // then blurs along its path.
  kEnabled,
  // Every camera ray is cast at the frame's time, which gives a sharp
  // instant.
  kDisabled,
};

// Whether a render product renders the lens's depth of field, or a
// pinhole. include/umbra/render/backend/camera/camera_rays.h explains the
// camera.
enum class DepthOfField : std::uint8_t {
  // Camera rays leave from points across the lens, so what lies off the
  // plane in focus blurs. It applies only to a perspective camera whose
  // f-stop and focus distance are positive.
  kEnabled,
  // Every camera ray leaves from the lens's center, so everything is sharp.
  kDisabled,
};

// The pixels of a data window, as a half-open range of pixels of raster
// space. The columns run from first.x() to end.x(), and the rows from
// first.y() to end.y(), the ends excluded. With overscan, the coordinates
// go below 0 or beyond the resolution.
struct PixelWindow {
  // The first pixel: its column, from the left, and its row, from the top.
  base::math::Point2i<base::math::Raster> first;
  // The pixel after the last: the column after the last, and the row after
  // the last.
  base::math::Point2i<base::math::Raster> end;

  // Whether the window has no pixel: either end lies at or before its
  // start.
  UMBRA_HOST_DEVICE [[nodiscard]] bool IsEmpty() const UMBRA_NONBLOCKING {
    return end.x() <= first.x() || end.y() <= first.y();
  }
  // The number of columns; 0 or negative when IsEmpty.
  UMBRA_HOST_DEVICE [[nodiscard]] std::int32_t width() const UMBRA_NONBLOCKING {
    return end.x() - first.x();
  }
  // The number of rows; 0 or negative when IsEmpty.
  UMBRA_HOST_DEVICE [[nodiscard]] std::int32_t height() const
      UMBRA_NONBLOCKING {
    return end.y() - first.y();
  }
  // The columns and the rows, as a vector of raster space; either is 0 or
  // negative when IsEmpty.
  UMBRA_HOST_DEVICE [[nodiscard]] base::math::Vector2i<base::math::Raster>
  size() const UMBRA_NONBLOCKING {
    return end - first;
  }

  friend bool operator==(const PixelWindow&, const PixelWindow&) = default;
};

// The image of a render product, as a device renders it.
struct Image {
  // The image's size in pixels, width then height, R_w and R_h. NDC spans
  // this size.
  std::array<std::int32_t, 2> resolution{};
  // The pixels the product renders: its data window, which may overscan
  // the resolution.
  PixelWindow window;
  // r, the width of a pixel over its height, before the aperture is
  // conformed. It is 1 for square pixels, and 2 for anamorphic footage
  // squeezed by 2.
  float pixel_aspect_ratio = 1.0F;
  // What gives way when the aperture's aspect ratio and the image's differ.
  AspectRatioConformPolicy aspect_ratio_conform_policy =
      AspectRatioConformPolicy::kExpandAperture;
};

// The pixels of an image of `resolution` whose centers lie in
// `data_window_ndc`, edges included. The window is (xmin, ymin, xmax, ymax)
// in NDC. Where the window overscans the image, the pixels lie beyond it.
// The result is empty when no center lies in the window.
[[nodiscard]] PixelWindow PixelWindowOf(
    const std::array<std::int32_t, 2>& resolution,
    const std::array<float, 4>& data_window_ndc);

// The aperture a camera sees an image through once conformed, and the
// aspect ratio of the image's pixels.
struct ConformedAperture {
  // The aperture's width and height. Their ratio is the image's aspect
  // ratio, computed with pixel_aspect_ratio below.
  std::array<base::quantity::Meters<double>, 2> aperture{};
  // The width of a pixel over its height. It is the image's own, except
  // under kAdjustPixelAspectRatio. There it is the ratio that makes the
  // image's aspect ratio equal the aperture's.
  double pixel_aspect_ratio = 1.0;
};

// Conforms `aperture`, width then height, to an image of `resolution`
// pixels, as `policy` says. `pixel_aspect_ratio` is the aspect ratio of the
// image's pixels. The file's description explains each policy. The
// aperture's height and the resolution must be positive.
[[nodiscard]] ConformedAperture ConformAperture(
    const std::array<base::quantity::Meters<double>, 2>& aperture,
    const std::array<std::int32_t, 2>& resolution, double pixel_aspect_ratio,
    AspectRatioConformPolicy policy);

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
