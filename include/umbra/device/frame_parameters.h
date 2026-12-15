// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frame parameters: what a device renders a render product with, besides
// its render data. They are everything that may change from one product to the
// next while the render data stays committed: the frame's number, the shutter,
// the camera, the image, whether motion blur and depth of field are on, the
// samples per pixel, the render vars to fill and what asks the device for
// copies of its film. See include/umbra/device/device.h for devices and frames,
// and include/umbra/device/pass_counter.h for the sample passes a product
// renders in.
//
// A device reads them only during its render of the product, so they
// cross the boundary of the GPU module as views
// (include/umbra/device/gpu/module_abi.h); this header holds them apart from
// the Device interface so that the module's ABI includes them alone.

#pragma once

#include <cstdint>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/device/image.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// How the host asks the devices for copies of their films while they
// render; see include/umbra/device/host_film.h, which includes this header
// and so cannot be included by it.
class CopyRequest;
// What tells a render node's devices when a partial film is due; see the
// same header.
class FilmSchedule;

// The interval a frame integrates, in frames relative to the frame: when the
// shutter opens and when it closes. Both are 0 when there is no motion blur.
// The motion samples of a prim that moves are equally spaced over it, the
// first when it opens and the last when it closes; a prim that does not move
// has one sample, at the frame. Each camera ray samples a time within it,
// which is what blurs what moves (see src/delegate/motion.h).
struct Shutter {
  // When the shutter opens, in frames relative to the frame: -0.25 opens a
  // quarter of a frame before it.
  double open = 0.0;
  // When the shutter closes, in frames relative to the frame.
  double close = 0.0;

  friend bool operator==(const Shutter&, const Shutter&) = default;
};

// A render var a device renders, and the render buffer it fills. The
// render buffer is host memory the render pass owns, which no device
// writes: the render pass merges the devices' films into it (TakeFilms).
struct FilmVar {
  // The quantity the var holds (see include/umbra/device/image.h).
  VarSource source = VarSource::kColor;
  // The render buffer's pixels, float32: `channels` values per pixel of the
  // data window, the pixels row by row from its top left.
  std::span<float> pixels;
  // The values per pixel of the render buffer, at least 1: its channels in
  // the render product's file, which may be fewer or more than the var's
  // quantity has (see include/umbra/device/film_layout.h).
  std::uint32_t channels = 1;
  // How its plane folds, as the product's layout gives it (see FoldKind in
  // include/umbra/device/film_layout.h).
  FoldKind fold = FoldKind::kMean;
};

// What a device renders a render product with, besides its render data:
// everything that may change from one product to the next while the
// render data stays committed. It is valid during Device::Render only.
struct FrameParameters {
  // The frame's number in the run, from 0, in the order of the run's time
  // codes: the same on every render node and in a resumed run, since the
  // coordinator numbers the frames. Its samples are drawn by it, so that two
  // frames' noise differs (see include/umbra/sampling/sampler.h).
  std::uint32_t number = 0;
  // The interval the product integrates.
  Shutter shutter;
  // The camera it sees through: a camera the devices hold from the commits
  // (see include/umbra/camera/camera_rays.h).
  CameraId camera{};
  // Its resolution, data window and how the aperture conforms to it (see
  // include/umbra/device/image.h).
  Image image;
  // Whether camera rays sample times within the shutter, or all take the
  // frame's instant.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether camera rays sample the lens, or all leave from a pinhole.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
  // The samples each pixel takes, at least 1: the number of camera rays
  // whose Monte Carlo estimate is the pixel's value (see
  // include/umbra/sampling/sampler.h).
  std::uint32_t samples_per_pixel = 1;
  // The render vars it renders, each a plane of its film.
  std::span<const FilmVar> vars;
  // What asks it for its film between two batches, a render node's partial
  // films (CopyRequest); null when nothing does, and it copies its film once,
  // after its last batch, for the merge. It outlives the render.
  const CopyRequest* UMBRA_NULLABLE copies = nullptr;
  // On a render node, what each device asks after each batch whether a
  // partial film of the product is due, which raises `copies` when it is;
  // with it, a device answers a copy request by handing its film over and
  // restarting it at zero passes, swap and zero, rather than by copying
  // it (see include/umbra/device/host_film.h). Null for a counter of its
  // own, as the tests and benchmarks of a device render. It outlives the
  // render.
  FilmSchedule* UMBRA_NULLABLE partial_films = nullptr;
};

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
