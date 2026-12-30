// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The image that a render product holds: its pixels, which of them are
// rendered, and how the camera's view fits them. This file owns pixel
// coordinates, NDC, the data window, and how the aperture conforms to the
// image. The coordinator node and the render nodes make the same Image from the
// render settings, and the devices render it.
//
// Pixel coordinates. An image is a grid of pixels, R_w across and R_h down.
// Positions on it are counted in pixels from the top left corner, x to the
// right and y down. Each pixel is a square of side 1:
//
//    (0, 0) ──▶ x
//      │ ┌─────┬─────┬─────┐
//      ▼ │  ·  │  ·  │  ·  │   row 0
//      y ├─────┼─────┼─────┤
//        │  ·  │  ·  │  ●  │   row 1
//        └─────┴─────┴─────┘
//          col 0 col 1 col 2
//
// A whole number names a corner between pixels. The center of a pixel lies half
// a pixel further on, both ways. So the center of the pixel at column 2 and row
// 1, the large dot, is at (2.5, 1.5). An OpenEXR file counts its rows from the
// top too. The rays of a pixel lie around its center
// (include/umbra/render/backend/camera/camera_rays.h).
//
// NDC. The point (320, 240) is the middle of an image of 640 × 480, and the
// corner of one of 320 × 240. To name a place whatever the resolution, one
// counts in fractions of the image's width and height. These are normalized
// device coordinates, NDC. The middle is always (0.5, 0.5). Two kinds of NDC
// are in use, and they differ in which way y runs:
//
//      UsdRender's                    OpenEXR's
//
//   (0, 1) ┌─────┐ (1, 1)          (0, 0) ┌─────┐ (1, 0)
//          │     │                        │     │
//   (0, 0) └─────┘ (1, 0)          (0, 1) └─────┘ (1, 1)
//
// - UsdRender, the part of OpenUSD that describes renders, counts up from the
//   bottom left. The data window below is given in it.
// - OpenEXR counts down from the top left. The matrix worldToNDC, which a
//   product's file carries, leads to it. CameraToNdc makes its last step
//   (include/umbra/render/backend/camera/camera_rays.h).
//
// From a point (x, y) in pixels to UsdRender's NDC (u, v), the y is flipped:
//
//   u = x / R_w,   v = 1 − y / R_h
//
// On an image of 8 × 4 pixels, the center of the top left pixel is (0.5, 0.5).
// It has u = 0.5 / 8 = 1/16 and v = 1 − 0.5 / 4 = 7/8.
//
// The data window. Someone who works on one corner of an image does not want to
// wait for the rest. Someone else wants more than the image: a later step that
// blurs or bends the picture also needs what lies a little past its edges. So a
// product says which rectangle it renders, its data window. The render settings
// give the rectangle in UsdRender's NDC, as dataWindowNDC. The product renders
// each pixel whose center lies in the rectangle, or on its edge.
//
// Take an image of 8 × 4 pixels, and the window from (0.25, 0) to (0.75, 0.5).
// It runs from x = 2 to x = 6, and over the lower half of the image. So it
// holds the columns 2 to 5 of the rows 2 and 3:
//
//   row 0   · · · · · · · ·
//   row 1   · · · · · · · ·
//   row 2   · · ■ ■ ■ ■ · ·
//   row 3   · · ■ ■ ■ ■ · ·
//
// - A window smaller than the image crops it, as here.
// - A window larger than the image overscans it. Its pixels past the left and
//   the top edge have negative coordinates. The window from (−0.25, −0.25) to
//   (1.25, 1.25) gives the columns −2 to 9 and the rows −1 to 4 of this image.
//
// A pixel keeps its coordinates whatever the window. Memory holds the pixels of
// the data window alone (include/umbra/contract/film/film_layout.h).
//
// A run may also narrow the data window for itself alone, with `umbra render
// --crop`. Each product then renders the part of its data window that the crop
// covers too (include/umbra/contract/product/crop.h).
//
// Conforming the aperture. The aperture is the size of the camera's film, such
// as 36 × 24 mm (include/umbra/render/backend/camera/camera_model.h). The scene
// gives it on the camera, and the resolution on the render settings, so the two
// may differ in shape. The shape is the aspect ratio, the width over the
// height. A film of 36 × 24 mm has 1.5, and an image of 1920 × 1080 has 1.78.
// If one were stretched over the other, a ball would come out as an egg.
//
// So something has to give way before the camera sees the image. Making the
// aperture match is called conforming it. UsdRender has five policies. For this
// film and this image, they give:
//
//   policy                what changes                      the aperture, mm
//   expand                it grows, one way                 42.67 × 24
//   crop                  it shrinks, one way               36 × 20.25
//   adjust width          the width, larger or smaller      42.67 × 24
//   adjust height         the height, larger or smaller     36 × 20.25
//   adjust pixel aspect   the pixels, 0.84 as wide as tall  36 × 24
//
// Expand shows all that the film would, and more at the sides. Crop loses some
// at the top and the bottom, and adds nothing:
//
//          expand                    crop
//   ┌─┬───────────────┬─┐      ┌───────────────┐
//   │+│               │+│      ├───────────────┤
//   │+│   the film    │+│      │   the film    │
//   │+│               │+│      ├───────────────┤
//   └─┴───────────────┴─┘      └───────────────┘
//   + is added                 the two strips are lost
//
// For an image less wide than the film, expand makes the height grow, and crop
// makes the width shrink. An image of 1000 × 1000 gives 36 × 36 mm and
// 24 × 24 mm.
//
// Pixels need not be square. The pixel aspect ratio r is a pixel's width over
// its height. It counts in the shape of the image:
//
//   α = R_w · r / R_h
//
// With the film a_w wide and a_h high, a new width is a_h · α, and a new height
// is a_w / α. The last policy keeps the film, and finds the r that makes the
// image match it:
//
//   r = (a_w / a_h) · R_h / R_w
//
// Here that is 1.5 · 1080 / 1920 = 0.84. The film may also lie off the lens's
// axis, by the aperture offset. Conforming leaves that offset as it is.
//
// Source:
// - Pixar, "UsdRender : USD Render Schema", OpenUSD,
//   https://openusd.org/release/api/usd_render_page_front.html; the attributes
//   dataWindowNDC and aspectRatioConformPolicy.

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

// What gives way when the aperture and the image differ in shape, as UsdRender
// defines it. The file's description explains the policies.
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

// The quantities that a device renders, one for each render var. Each value is
// the mean of the pixel's samples. include/umbra/contract/product/render_vars.h
// explains render vars, and each quantity.
enum class VarSource : std::uint8_t {
  // The light that reaches the film, in CIE XYZ
  // (include/umbra/base/colorimetry/colorimetry.h), then the alpha. The light
  // is a radiance in nits (include/umbra/render/frontend/delegate/light.h),
  // scaled by the camera's exposure.
  kColor,
  // The distance along the camera ray to the first hit, in meters. It is
  // infinite when any of the pixel's rays meets nothing.
  kDepth,
  // The geometric normal of the first hit, in world space, on the side that
  // the ray comes from.
  kNormal,
  // The albedo of the first hit, one number per channel: its base color
  // (include/umbra/render/backend/material/base_color.h). The denoiser reads
  // it.
  kAlbedo,
  // The main direction of the guiding field at the first hit, in world space:
  // the direction from which the field expects the most light
  // (GuidingField::MainDirection in
  // include/umbra/render/backend/guiding/guiding_field.h). It is 0 where the
  // ray meets nothing, where the field has no answer, and in a frame without
  // a field.
  kGuiding,
};

// How a render var's plane of a film folds: how it merges, pixel by pixel, with
// the same plane of another film of the product. The devices, the render nodes
// and the coordinator node all merge films, and have to do it alike.
// include/umbra/contract/film/film_layout.h owns the folds and explains each
// kind.
enum class FoldKind : std::uint8_t {
  // Each float is the mean of the samples taken so far, and folds alone.
  kMean,
  // The floats of a pixel are a short list of entries, sorted by importance,
  // and fold together. No film holds a plane of this kind.
  kRankedEntries,
};

// Whether a render product shows all that happens while the shutter is open,
// or the frame's instant alone.
// include/umbra/render/frontend/delegate/motion.h explains motion blur.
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

// The pixels of a data window. The columns run from first.x() up to end.x(),
// and the rows from first.y() up to end.y(). The ends are excluded: a window
// from 2 to 6 holds the columns 2, 3, 4 and 5. With overscan, the coordinates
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
  // The pixels of the data window that the scene gives, before the crop of
  // the run (include/umbra/contract/product/crop.h). It is `window` when the
  // run has no crop. The learning phase of path guiding traces it.
  PixelWindow scene_window{};
  // r, the width of a pixel over its height, before the aperture is
  // conformed. It is 1 for square pixels. It is 2 for anamorphic footage
  // squeezed by 2: the lens halved the width of the picture on the film, so
  // each pixel is shown twice as wide.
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
