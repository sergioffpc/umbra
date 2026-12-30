// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The small image and the passes of a learning phase.
// include/umbra/contract/pass/learning.h explains them.

#include "umbra/contract/pass/learning.h"

#include <cstdint>

#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/product/image.h"

namespace umbra::contract::pass {
namespace {

// `value` over kLearningStride, rounded down, also below 0.
std::int32_t Down(std::int32_t value) {
  return value >= 0 ? value / kLearningStride
                    : -((-value + kLearningStride - 1) / kLearningStride);
}

// `value` over kLearningStride, rounded up, also below 0.
std::int32_t Up(std::int32_t value) { return -Down(-value); }

}  // namespace

product::Image LearningImage(const product::Image& image) {
  product::Image small = image;
  small.resolution = {Up(image.resolution.at(0)), Up(image.resolution.at(1))};
  // The learning phase traces the scene's window, whatever the crop of the
  // run, so that a cropped run learns the field of the full render.
  small.window = {
      .first = base::math::Point2i<base::math::Raster>(
          Down(image.scene_window.first.x()),
          Down(image.scene_window.first.y())),
      .end = base::math::Point2i<base::math::Raster>(
          Up(image.scene_window.end.x()), Up(image.scene_window.end.y())),
  };
  small.scene_window = small.window;
  return small;
}

base::quantity::PassIndex LearningPass(RoundIndex round,
                                       base::quantity::PassIndex pass) {
  return kLearningFirstPass +
         base::quantity::PassCount(round.Value() * kLearningPasses.Value()) +
         base::quantity::PassCount(pass.Value());
}

}  // namespace umbra::contract::pass
