// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frame parameters: what a device renders a render product with,
// besides its render data. They hold everything that may change from one
// product to the next while the render data stays committed:
// - the frame's number, the shutter and the camera;
// - the image;
// - whether motion blur and depth of field are on;
// - the samples per pixel and the render vars to fill;
// - what asks the device for copies of its film.
//
// See include/umbra/device/pipeline/device.h for devices and frames, and
// include/umbra/contract/pass/pass_counter.h for the sample passes a product
// renders in.
//
// A device reads the frame parameters only during its render of the
// product. So they cross the boundary of the GPU module as views
// (include/umbra/device/gpu/module_abi.h). This header holds them apart from
// the Device interface, so that the module's ABI includes them alone.

#pragma once

#include <cstdint>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/image.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// The interval a frame integrates: when the shutter opens and when it
// closes, in frames relative to the frame
// (include/umbra/base/quantity/shutter_time.h). Both are 0 when there is no
// motion blur. The motion samples of a prim that moves are equally spaced
// over the shutter. The first is at the open, and the last at the close. A
// prim that does not move has one sample, at the frame. Each camera ray
// samples a time within the shutter, and that blurs what moves (see
// include/umbra/render/frontend/delegate/motion.h).
struct Shutter {
  // When the shutter opens: -0.25 opens a quarter of a frame before the
  // frame.
  base::quantity::FrameOffset open{0.0};
  // When the shutter closes.
  base::quantity::FrameOffset close{0.0};

  friend bool operator==(const Shutter&, const Shutter&) = default;
};

// A render var a device renders, and the render buffer it fills. The
// render buffer is host memory that the render pass owns. No device writes
// it: the render pass merges the device films into it (TakeFilms).
struct FilmVar {
  // The quantity the var holds (see include/umbra/contract/product/image.h).
  VarSource source = VarSource::kColor;
  // The render buffer's pixels, float32: `channels` values per pixel of the
  // data window. The pixels go row by row from the data window's top left.
  std::span<float> pixels;
  // The values per pixel of the render buffer, at least 1. They are the
  // var's channels in the render product's file. They may be fewer or more
  // than the var's quantity has (see
  // include/umbra/contract/film/film_layout.h).
  base::quantity::ChannelCount channels{1};
  // How the var's plane folds, as the product's layout gives it (see
  // FoldKind in include/umbra/contract/film/film_layout.h).
  FoldKind fold = FoldKind::kMean;
};

// What a device renders a render product with, besides its render data.
// It holds everything that may change from one product to the next while
// the render data stays committed. It is valid during Device::Render only.
struct FrameParameters {
  // The frame's number in the run, from 0, in the order of the run's time
  // codes. The coordinator node numbers the frames. So the number is the same
  // on every render node, and in a resumed run. The sampler draws the frame's
  // samples by it, so two frames' noise differs (see
  // include/umbra/render/backend/sampler/sampler.h).
  base::quantity::FrameIndex number{0};
  // The interval the product integrates.
  Shutter shutter;
  // The camera the product sees through. The devices hold it from the
  // commits (see include/umbra/render/backend/camera/camera_rays.h).
  prim::CameraId camera{};
  // The product's resolution and data window, and how the aperture conforms
  // to them (see include/umbra/contract/product/image.h).
  Image image;
  // Whether camera rays sample times within the shutter, or all take the
  // frame's instant.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether camera rays sample the lens, or all leave from a pinhole.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
  // The samples each pixel takes, at least 1. It is the number of camera
  // rays whose Monte Carlo estimate is the pixel's value (see
  // include/umbra/render/backend/sampler/sampler.h).
  base::quantity::SampleCount samples_per_pixel{1};
  // The render vars the device renders, each a plane of its device film.
  std::span<const FilmVar> vars;
  // What asks the device for its film between two batches: a render node's
  // partial films (CopyRequest). It is null when nothing asks. The device
  // then copies its film once, after its last batch, for the merge. It
  // outlives the render.
  const CopyRequest* UMBRA_NULLABLE copies = nullptr;
  // On a render node, what each device asks, after each batch, whether a
  // partial film of the product is due. It raises `copies` when one is due.
  // With it, a device answers a copy request by swap and zero: it hands its
  // film over and restarts it at zero passes, rather than copying it (see
  // include/umbra/contract/film/host_film.h). It is null for a counter of the
  // device's own, as in the tests and benchmarks of a device. It outlives
  // the render.
  FilmSchedule* UMBRA_NULLABLE partial_films = nullptr;
};

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
