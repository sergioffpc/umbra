// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the pixels of a data window are found, and how an aperture is conformed
// to an image. The host does both, and no device. The data window, its NDC and
// the conform policies are explained in
// include/umbra/contract/product/image.h.
//
// PixelWindowOf finds the pixels of a data window:
// 1. Multiply the window's edges by the resolution. They are then in pixels.
// 2. Flip y, since NDC counts up and rows count down. The window's top edge,
//    ymax, gives the first row.
// 3. On each axis, take the pixels whose centers lie between the two edges, or
//    on one of them (PixelRange).
//
// ConformAperture conforms an aperture:
// 1. Compute the image's aspect ratio, α = R_w · r / R_h.
// 2. Make two apertures of that shape. One keeps the height and changes the
//    width. The other keeps the width and changes the height.
// 3. Return the one that the policy picks. An image wider than the aperture
//    needs more width or less height. So expand picks the changed width, and
//    crop the changed height. For a less wide image, it is the reverse.
// 4. Under adjust pixel aspect ratio, return the aperture as it is, with the
//    pixel aspect ratio that fits it.

#include "umbra/contract/product/image.h"

#include <array>
#include <cmath>
#include <cstdint>

#include "umbra/base/quantity/quantity.h"

namespace umbra::contract::product {
namespace {

// The pixels along one axis whose centers lie from `low` to `high`, both in
// pixels and both included: the first of them, and the one after the last.
//
// The center of pixel i is at i + 0.5. It is not before `low` when i is at
// least low − 0.5, rounded up. It is not after `high` when i is at most high −
// 0.5, rounded down. From 2 to 6, that is from 1.5 up to 2, and from 5.5 down
// to 5: the pixels 2 to 5. When no center lies between the bounds, the second
// number is not above the first.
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
      .first = {columns.at(0), rows.at(0)},
      .end = {columns.at(1), rows.at(1)},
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
  // For an image wider than the aperture, expanding widens the aperture, and
  // cropping lowers its height. For a less wide image, the reverse holds.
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
