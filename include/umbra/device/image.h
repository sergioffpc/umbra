// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The image a render product holds, as its render settings frame it: its
// resolution, the pixels of its data window, the quantities its render vars
// hold, and how the camera's aperture is conformed to the image when their
// aspect ratios differ, as UsdRender defines it.
//
// Pixel coordinates. An image of resolution R_w × R_h pixels is a grid on
// the film, numbered from the top left, x to the right and y down, as in an
// OpenEXR file. Pixel (i, j), column i and row j, covers the square
// [i, i + 1) × [j, j + 1) in continuous pixel coordinates, and its center
// is (i + 1/2, j + 1/2): that is the point a sample with no filter offset
// sees (see include/umbra/device/camera_rays.h).
//
// NDC. Normalized device coordinates place a point of the film by the
// fraction of the image's width and height it lies at, whatever the
// resolution. UsdRender's NDC runs from (0, 0) at the bottom left of the
// image to (1, 1) at its top right, so y is flipped from pixel coordinates:
//
//   u = x / R_w,   v = 1 − y / R_h
//
// with (x, y) in pixel coordinates. OpenEXR's worldToNDC, which a render
// product's file carries, uses another NDC, (0, 0) at the top left and y
// down; CameraToNdc gives that one (see include/umbra/device/camera_rays.h).
//
// The data window. A product need not render every pixel of its image: its
// render settings give a dataWindowNDC, a rectangle in UsdRender's NDC, and
// the product renders the pixels whose centers lie in it, edges included.
// A window within [0, 1]² crops the image; one beyond it overscans, and
// renders pixels outside the image, at negative coordinates or at and
// beyond the resolution, which a later step (a lens distortion, a blur)
// may need. The film and the render buffers cover the data window alone
// (see include/umbra/device/film.h).
//
// Aspect ratio conform. The camera's aperture, a_w × a_h in meters, has the
// aspect ratio α_a = a_w / a_h; the image has α_i = R_w · r / R_h, with r
// the pixel aspect ratio, a pixel's width over its height. When they
// differ, the camera cannot show its aperture exactly on the image, and
// the policy picks what gives way:
//
// - Expand: the aperture grows in one dimension until α_a = α_i, so it
//   shows all it did and more: its width becomes a_h · α_i when the image
//   is wider (α_i > α_a), its height a_w / α_i when it is taller.
// - Crop: the aperture shrinks in one dimension, so it shows less: its
//   height becomes a_w / α_i when the image is wider, its width a_h · α_i
//   when it is taller.
// - Adjust width: the width becomes a_h · α_i, whichever is wider.
// - Adjust height: the height becomes a_w / α_i.
// - Adjust pixel aspect ratio: the aperture is kept, and the pixels change
//   shape to fit it, r = α_a · R_h / R_w.
//
// The aperture's offset is not conformed: it shifts the conformed
// aperture's center as it shifted the original's.

#ifndef UMBRA_DEVICE_IMAGE_H_
#define UMBRA_DEVICE_IMAGE_H_

#include <array>
#include <cstdint>

#include "umbra/core/safety.h"
#include "umbra/device/single_source.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// How the aspect ratio of the aperture is conformed to that of the image
// when they differ, as UsdRender defines it.
enum class AspectRatioConformPolicy : std::uint8_t {
  // The aperture grows in width or in height until it matches: the image
  // shows everything the aperture did, and more on two sides.
  kExpandAperture,
  // The aperture shrinks in width or in height until it matches: the image
  // shows part of what the aperture did, filling it.
  kCropAperture,
  // The aperture's width changes to match.
  kAdjustApertureWidth,
  // The aperture's height changes to match.
  kAdjustApertureHeight,
  // The aperture is kept, and the pixels' aspect ratio changes to match.
  kAdjustPixelAspectRatio,
};

// The quantity a render var of a product holds per pixel, each the mean of
// the pixel's samples (see include/umbra/render/render_vars.h for render vars
// and render products).
enum class VarSource : std::uint8_t {
  // The radiance reaching the film (the flux a ray carries per unit projected
  // area and solid angle, in W/(m²·sr); see
  // src/delegate/light.h), RGB in ACEScg, with an alpha, the
  // pixel's coverage. The placeholder integrator writes a stand-in, the
  // unlit base color of the first hit (see include/umbra/device/film.h).
  kColor,
  // The distance along the camera ray to the first hit, in meters.
  kDepth,
  // The geometric normal of the first hit, in world space, facing the ray.
  kNormal,
  // The diffuse reflectance of the first hit, from 0 to 1 per channel, for
  // the denoiser: its base color (include/umbra/device/base_color.h).
  kAlbedo,
};

// How a render var's plane of a film folds with the same plane of another
// film of the product, pixel by pixel; include/umbra/device/film.h owns
// the folds and explains each kind.
enum class FoldKind : std::uint8_t {
  // Each float is a running mean, and folds alone.
  kMean,
  // A pixel's floats are K ranked entries, and fold together; no film holds
  // one yet.
  kRankedEntries,
};

// Whether a render product integrates the shutter, or the frame's instant
// (see src/delegate/motion.h for motion blur).
enum class MotionBlur : std::uint8_t {
  // Each camera ray is cast at a time drawn within the shutter, so that
  // what moves blurs along its path.
  kEnabled,
  // Every camera ray is cast at the frame's time: a sharp instant.
  kDisabled,
};

// Whether a render product renders the lens's depth of field, or a pinhole
// (see include/umbra/device/camera_rays.h).
enum class DepthOfField : std::uint8_t {
  // Camera rays leave from points across the lens, so that what lies off
  // the plane in focus blurs; only for a perspective camera whose f-stop
  // and focus distance are positive.
  kEnabled,
  // Every camera ray leaves from the lens's center: everything is sharp.
  kDisabled,
};

// The pixels of a data window, as a half-open range of pixel coordinates:
// x from x_min to x_end, y from y_min to y_end, excluded. With overscan,
// its coordinates go below 0 or beyond the resolution.
struct PixelWindow {
  // The first column, from the left.
  std::int32_t x_min = 0;
  // The first row, from the top.
  std::int32_t y_min = 0;
  // The column after the last.
  std::int32_t x_end = 0;
  // The row after the last.
  std::int32_t y_end = 0;

  // Whether it has no pixel: either end at or before its start.
  UMBRA_HOST_DEVICE [[nodiscard]] bool IsEmpty() const UMBRA_NONBLOCKING {
    return x_end <= x_min || y_end <= y_min;
  }
  // The number of columns; 0 or negative when IsEmpty.
  UMBRA_HOST_DEVICE [[nodiscard]] std::int32_t width() const UMBRA_NONBLOCKING {
    return x_end - x_min;
  }
  // The number of rows; 0 or negative when IsEmpty.
  UMBRA_HOST_DEVICE [[nodiscard]] std::int32_t height() const
      UMBRA_NONBLOCKING {
    return y_end - y_min;
  }

  friend bool operator==(const PixelWindow&, const PixelWindow&) = default;
};

// The image of a render product, as a device renders it.
struct Image {
  // Its size in pixels, width then height, R_w and R_h: what NDC spans.
  std::array<std::int32_t, 2> resolution{};
  // The pixels it renders: its data window, which may overscan the
  // resolution.
  PixelWindow window;
  // The width of a pixel over its height, r, before the aperture is
  // conformed: 1 for square pixels, 2 for anamorphic footage squeezed by 2.
  float pixel_aspect_ratio = 1.0F;
  // What gives way when the aperture's aspect ratio and the image's differ.
  AspectRatioConformPolicy aspect_ratio_conform_policy =
      AspectRatioConformPolicy::kExpandAperture;
};

// The NDC (UsdRender's: y up from the bottom) of the center of the pixel at
// `column` and `row` of an image of `resolution` pixels, width then height:
// ((i + 1/2) / R_w, 1 − (j + 1/2) / R_h). Any column and row, overscan
// included.
[[nodiscard]] std::array<double, 2> PixelCenterNdc(
    const std::array<std::int32_t, 2>& resolution, std::int32_t column,
    std::int32_t row);

// The pixels of an image of `resolution` whose centers lie in
// `data_window_ndc` (xmin, ymin, xmax, ymax, in NDC), its edges included:
// beyond the image where the window overscans it. Empty when no center lies
// in it.
[[nodiscard]] PixelWindow PixelWindowOf(
    const std::array<std::int32_t, 2>& resolution,
    const std::array<float, 4>& data_window_ndc);

// The aperture a camera sees an image through once conformed, and the
// aspect ratio of the image's pixels.
struct ConformedAperture {
  // Its width and height, in the units of the camera's aperture (meters in
  // render data), with the image's aspect ratio.
  std::array<double, 2> aperture{};
  // The width of a pixel over its height: the image's own, but under
  // kAdjustPixelAspectRatio, where it is what makes the image's aspect
  // ratio the aperture's.
  double pixel_aspect_ratio = 1.0;
};

// Conforms `aperture`, width then height, to an image of `resolution`
// pixels whose aspect ratio is `pixel_aspect_ratio`, as `policy` says (see
// the file's description for each policy). The aperture's height and the
// resolution must be positive.
[[nodiscard]] ConformedAperture ConformAperture(
    const std::array<double, 2>& aperture,
    const std::array<std::int32_t, 2>& resolution, double pixel_aspect_ratio,
    AspectRatioConformPolicy policy);

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_DEVICE_IMAGE_H_
