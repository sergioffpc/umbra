// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a film's plane becomes a var's pixels: see
// include/umbra/render/film_color.h.
//
// 1. A plane that holds what its var shows is copied.
// 2. One of XYZ is read four floats at a time, a pixel's light and its alpha:
//    the light goes through the matrix of device::ToAcescg, the alpha stays.

#include "umbra/render/film_color.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/color.h"
#include "umbra/device/colorimetry.h"

namespace umbra::render {
namespace {

// The floats of a pixel of light: X, Y, Z and the alpha.
constexpr std::size_t kLightChannels = 4;

}  // namespace

void ShowPlane(FilmValue value, std::span<const float> plane,
               std::span<float> shown) {
  UMBRA_EXPECTS(plane.size() == shown.size(),
                "a var shows as many floats as its plane holds");
  if (value == FilmValue::kAsShown) {
    std::ranges::copy(plane, shown.begin());
    return;
  }
  UMBRA_EXPECTS(plane.size() % kLightChannels == 0,
                "a pixel of light is X, Y, Z and an alpha");
  for (std::size_t first = 0; first < plane.size(); first += kLightChannels) {
    std::array<float, kLightChannels> pixel{};
    std::ranges::copy(plane.subspan(first, kLightChannels), pixel.begin());
    const device::Color color = device::ToAcescg(
        {.xyz = {std::get<0>(pixel), std::get<1>(pixel), std::get<2>(pixel)}});
    std::ranges::copy(color.rgb, pixel.begin());
    std::ranges::copy(pixel, shown.subspan(first, kLightChannels).begin());
  }
}

}  // namespace umbra::render
