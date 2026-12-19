// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The image plane's arithmetic, on the host: the pixels a data window
// covers, and the aperture conformed to the image.
//
// include/umbra/contract/product/image.h explains pixel coordinates,
// UsdRender's NDC, the data window and the conform policies.
//
// 1. A data window's pixels.
//    a. Scale the window's NDC edges to continuous pixel coordinates.
//    b. Flip v: the top edge, ymax, becomes the smaller row coordinate.
//    c. On each axis, the pixels whose centers i + 1/2 lie between the two
//       edges, included, form a half-open range.
// 2. The conform.
//    a. Compute the image's aspect ratio α_i = R_w · r / R_h.
//    b. Compute two candidate apertures: one with its width adjusted to
//       α_i, and one with its height adjusted.
//    c. Return the candidate the policy picks. Under Adjust pixel aspect
//       ratio, return the aperture as it is, with the pixel aspect ratio
//       that fits it.

#include "umbra/contract/product/image.h"

#include <array>
#include <cmath>
#include <cstdint>

#include "umbra/base/quantity/quantity.h"

namespace umbra::contract::product {
namespace {

// The first pixel and the end, excluded, of the pixels along an axis whose
// centers lie from `low` to `high`. Both bounds are in continuous pixel
// coordinates. The center of pixel i is at i + 0.5. So i + 0.5 ≥ low gives
// i ≥ ⌈low − 0.5⌉, and i + 0.5 ≤ high gives i ≤ ⌊high − 0.5⌋. The range is
// empty, end ≤ first, when no center lies between the bounds.
std::array<std::int32_t, 2> PixelRange(double low, double high) {
  return {
      static_cast<std::int32_t>(std::ceil(low - 0.5)),
      static_cast<std::int32_t>(std::floor(high - 0.5)) + 1,
  };
}

}  // namespace

PixelWindow PixelWindowOf(const std::array<std::int32_t, 2>& resolution,
                          const std::array<float, 4>& data_window_ndc) {
  const double width = resolution.at(0);
  const double height = resolution.at(1);
  const auto x_min = static_cast<double>(data_window_ndc.at(0));
  const auto y_min = static_cast<double>(data_window_ndc.at(1));
  const auto x_max = static_cast<double>(data_window_ndc.at(2));
  const auto y_max = static_cast<double>(data_window_ndc.at(3));
  const std::array<std::int32_t, 2> columns =
      PixelRange(x_min * width, x_max * width);
  // Rows count down from the top: NDC's y is flipped.
  const std::array<std::int32_t, 2> rows =
      PixelRange((1.0 - y_max) * height, (1.0 - y_min) * height);
  return {
      .x_min = columns.at(0),
      .y_min = rows.at(0),
      .x_end = columns.at(1),
      .y_end = rows.at(1),
  };
}

ConformedAperture ConformAperture(
    const std::array<base::quantity::Meters<double>, 2>& aperture,
    const std::array<std::int32_t, 2>& resolution, double pixel_aspect_ratio,
    AspectRatioConformPolicy policy) {
  const base::quantity::Meters<double> width = aperture.at(0);
  const base::quantity::Meters<double> height = aperture.at(1);
  const double image_aspect = static_cast<double>(resolution.at(0)) *
                              pixel_aspect_ratio /
                              static_cast<double>(resolution.at(1));
  const double aperture_aspect = width / height;
  // The aperture with its width set to the image's aspect ratio, and the
  // aperture with its height set to it. Each policy picks one of the two.
  const ConformedAperture adjust_width{
      .aperture = {height * image_aspect, height},
      .pixel_aspect_ratio = pixel_aspect_ratio,
  };
  const ConformedAperture adjust_height{
      .aperture = {width, width / image_aspect},
      .pixel_aspect_ratio = pixel_aspect_ratio,
  };
  // For an image wider than the aperture, expanding widens the aperture,
  // and cropping shortens it. For a taller image, the reverse holds.
  const bool wider_image = image_aspect > aperture_aspect;
  switch (policy) {
    case AspectRatioConformPolicy::kExpandAperture:
      return wider_image ? adjust_width : adjust_height;
    case AspectRatioConformPolicy::kCropAperture:
      return wider_image ? adjust_height : adjust_width;
    case AspectRatioConformPolicy::kAdjustApertureWidth:
      return adjust_width;
    case AspectRatioConformPolicy::kAdjustApertureHeight:
      return adjust_height;
    case AspectRatioConformPolicy::kAdjustPixelAspectRatio:
      break;
  }
  // kAdjustPixelAspectRatio: R_w · r / R_h = α_a gives r = α_a · R_h / R_w.
  return {
      .aperture = aperture,
      .pixel_aspect_ratio = aperture_aspect *
                            static_cast<double>(resolution.at(1)) /
                            static_cast<double>(resolution.at(0)),
  };
}

}  // namespace umbra::contract::product
