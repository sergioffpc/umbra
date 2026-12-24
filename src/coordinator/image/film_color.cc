// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a plane of a film becomes the pixels of its render var.
// include/umbra/coordinator/image/film_color.h says why.
//
// 1. A plane that holds what its var shows is copied.
// 2. A plane of light holds four floats per pixel: X, Y, Z and the alpha. For
//    each pixel, base::colorimetry::ToAcescg turns X, Y and Z into red, green
//    and blue. The alpha, the share of the pixel that is covered, stays as it
//    is.

#include "umbra/coordinator/image/film_color.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/product/film_value.h"

namespace umbra::coordinator::image {
namespace {

// The floats of a pixel of light: X, Y, Z and the alpha.
constexpr std::size_t kLightChannels = 4;

}  // namespace

void ShowPlane(contract::product::FilmValue value, std::span<const float> plane,
               std::span<float> shown) {
  UMBRA_EXPECTS(plane.size() == shown.size(),
                "a var shows as many floats as its plane holds");
  if (value == contract::product::FilmValue::kAsShown) {
    std::ranges::copy(plane, shown.begin());
    return;
  }
  UMBRA_EXPECTS(plane.size() % kLightChannels == 0,
                "a pixel of light is X, Y, Z and an alpha");
  for (std::size_t first = 0; first < plane.size(); first += kLightChannels) {
    std::array<float, kLightChannels> pixel{};
    std::ranges::copy(plane.subspan(first, kLightChannels), pixel.begin());
    const base::colorimetry::Color color = base::colorimetry::ToAcescg(
        {.xyz = {std::get<0>(pixel), std::get<1>(pixel), std::get<2>(pixel)}});
    std::ranges::copy(color.rgb, pixel.begin());
    std::ranges::copy(pixel, shown.subspan(first, kLightChannels).begin());
  }
}

}  // namespace umbra::coordinator::image
