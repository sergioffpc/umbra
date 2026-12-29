// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The frame parameters: what a device is told for each image that it renders.
// This file owns them, and what the shutter is.
//
// The problem. A device keeps the scene in its own memory: the meshes, the
// lights, the cameras. This is its render data
// (docs/adr/0013-devices-render-from-their-own-memory.md). It is large, and
// changes only from one frame to the next. But a frame may have several render
// products, its image files, and each may want another camera or another size.
// Changing the render data for every product would cost time.
//
// The solution. What may differ from one product to the next stays out of the
// render data. The device receives it with the call that renders the product:
//
// - the frame's number, the shutter and the camera;
// - the image (include/umbra/contract/product/image.h), and the order of its
//   image tiles (include/umbra/contract/product/image_tiles.h);
// - whether motion blur and depth of field are on;
// - the samples per pixel, and the render vars to fill;
// - how the host asks for the device's film
//   (include/umbra/contract/product/film_schedule.h).
//
// So two products of one frame, each with its own FrameParameters, render from
// the same render data. The host makes the parameters, and the devices read
// them. include/umbra/device/pipeline/device.h explains devices and frames.
//
// The shutter. A film camera opens its shutter for a moment, and what moves in
// that time leaves a blur. The shutter is that interval of time. It is counted
// in frames from the frame that is rendered:
//
//                the shutter
//                   ├───────┤
//   ────┼───────────┴───┼───┴───────────┼───▶ time, in frames
//      −1         −0.25 0  0.25         1
//
// Here it opens a quarter of a frame before the frame, and closes a quarter
// after it. Each camera ray has a time within the shutter, and meets the scene
// as it is at that time. What moves is held at a few equally spaced times, the
// first as the shutter opens and the last as it closes
// (include/umbra/render/frontend/delegate/motion.h).
//
// How they reach a GPU. A device reads the frame parameters only while it
// renders the product. So nothing has to be copied: the code for GPUs, a module
// that umbra loads as it runs, gets pointers to them
// (include/umbra/device/gpu/module_abi.h). They have a header of their own, so
// that the module needs nothing else of the devices' interface.

#pragma once

#include <cstdint>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/shutter_time.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/film_schedule.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::product {

// The shutter of a frame: when it opens and when it closes, in frames relative
// to the frame (include/umbra/base/quantity/shutter_time.h). Both are 0 when
// the render settings turn motion blur off. All products of a frame share one
// shutter, since the render data holds what moves at times within it.
struct Shutter {
  // When the shutter opens: -0.25 opens a quarter of a frame before the
  // frame.
  base::quantity::FrameOffset open{0.0};
  // When the shutter closes.
  base::quantity::FrameOffset close{0.0};

  friend bool operator==(const Shutter&, const Shutter&) = default;
};

// A render var that the devices render, and its render buffer in host memory.
// No device writes the buffer. Each device fills its own film, and the host
// merges the films into the buffer (film::TakeFilms in
// include/umbra/contract/film/host_film.h). The buffer outlives the render.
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
  // FoldKind in include/umbra/contract/product/image.h).
  FoldKind fold = FoldKind::kMean;
};

// What a device renders a render product with, besides its render data (see
// the file's description). A device reads it during Device::Render only.
struct FrameParameters {
  // The frame's number in the run, from 0, in the order of the run's time
  // codes. The random numbers of the frame's samples depend on it, so two
  // frames have different noise
  // (include/umbra/render/backend/sampler/sampler.h). The coordinator node
  // numbers the frames. So the number is the same on every render node, and in
  // a resumed run.
  base::quantity::FrameIndex number{0};
  // When the frame's shutter opens and closes.
  Shutter shutter;
  // The camera the product sees through. The devices hold it from the
  // commits (see include/umbra/render/backend/camera/camera_rays.h).
  prim::CameraId camera{};
  // The product's resolution and data window, and how the aperture conforms
  // to them (see include/umbra/contract/product/image.h).
  Image image;
  // The path along which a CPU device numbers the image tiles of the data
  // window, and starts them. The coordinator node reads it from the render
  // settings, and each render node gets it with the run. The image is the
  // same in every order, up to rounding.
  ImageTileOrder image_tile_order = ImageTileOrder::kHilbert;
  // Whether camera rays sample times within the shutter, or all take the
  // frame's instant.
  MotionBlur motion_blur = MotionBlur::kEnabled;
  // Whether camera rays sample the lens, or all leave from a pinhole.
  DepthOfField depth_of_field = DepthOfField::kEnabled;
  // The samples each pixel takes, at least 1. Each is one camera ray, and the
  // pixel's value is their mean
  // (include/umbra/render/backend/sampler/sampler.h).
  base::quantity::SampleCount samples_per_pixel{1};
  // The render vars the device renders, each a plane of its device film.
  std::span<const FilmVar> vars;
  // What asks the device for its film between two batches. It is null when
  // nothing asks. The device then gives its film once, after its last batch.
  // It outlives the render.
  const CopyRequest* UMBRA_NULLABLE copies = nullptr;
  // On a render node, what raises `copies` when a partial film of the product
  // is due. Each device asks it after each batch. With it, a device answers a
  // request by swap and zero: it hands its film over and restarts it at zero
  // passes, rather than copying it (include/umbra/contract/film/host_film.h).
  // It is null where no render node hands out the passes, as in the tests and
  // benchmarks of a device. It outlives the render.
  FilmSchedule* UMBRA_NULLABLE partial_films = nullptr;
};

}  // namespace umbra::contract::product

UMBRA_ASSUME_NONNULL_END
