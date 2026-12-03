// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What shows the render products while they render: umbra's interface to a
// viewer, which the tev display implements (apps/umbra/tev.h). A local
// render feeds it from its render buffers, merging the devices' films every
// few hundred milliseconds (src/delegate/render_pass.cc); the coordinator
// of a distributed render feeds it from the film it folds the render
// nodes' partial films into, read between two folds
// (include/umbra/coordinator/coordinator.h). Either way the display shows
// the whole data window, its noise clearing as the sample passes go.

#ifndef UMBRA_RENDER_DISPLAY_H_
#define UMBRA_RENDER_DISPLAY_H_

#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/render/render_product.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// What shows the products while they render, one at a time. The render
// calls it one call at a time, from a thread of its own: Begin as a
// product starts showing, Update for the whole window each time its vars'
// pixels hold the mean of more passes, once more when they hold the
// product's last pass, again once a denoise has filled its denoised vars,
// and End once it has rendered, failed or not.
// It never fails a render: a display that cannot show stops on its own.
class Display {
 public:
  Display() = default;
  Display(const Display&) = delete;
  Display& operator=(const Display&) = delete;
  Display(Display&&) = delete;
  Display& operator=(Display&&) = delete;
  virtual ~Display();

  // `product` starts showing, its pixels those of `vars`, every one of its
  // vars in its order, whose pixels stay valid until End.
  virtual void Begin(const RenderProduct& product,
                     std::span<const RenderedVar> vars) = 0;
  // The pixels of `region`, within the product's data window, have
  // changed: the mean of more samples, or final.
  virtual void Update(const device::PixelWindow& region) = 0;
  // The product has rendered, or failed.
  virtual void End() = 0;
};

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_DISPLAY_H_
