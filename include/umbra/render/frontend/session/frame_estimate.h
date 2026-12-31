// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What a session gives of a frame that it estimates without rendering it
// (include/umbra/render/frontend/session/session.h, Session::EstimateFrame).
// `umbra check` reads it
// (docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md).
// This file owns the frame estimate.
//
// The problem. A device's estimate of a frame
// (include/umbra/device/pipeline/memory_estimate.h) names each prim by its
// path in Hydra. An instanced prototype's path is one that Hydra makes up,
// such as /UsdNiPropagatedPrototypes/NoBindings/__Prototype_1/UsdNiInstancer/
// UsdNiPrototype/mesh, which says nothing of where the stage shows it. And the
// hints of a check (include/umbra/render/frontend/session/memory_hints.h) need
// to know which meshes the sync diced.
//
// The solution. Beside each device's estimate, the session gives what it
// alone knows of the stage: the places of each instanced prototype, for the
// memory tree (include/umbra/device/pipeline/memory_tree.h), and the meshes
// it diced, with their dicing rate.
//
// How a frame is estimated. The session syncs the frame as StartFrame does,
// from nothing: Hydra is built anew, so the change set adds every prim,
// diced. Each device then estimates it with the frame's products, on the
// calling thread, and commits nothing
// (device::pipeline::Device::EstimateMemory). A device's error stays in its
// entry.

#pragma once

#include <expected>
#include <string>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/device/pipeline/memory_estimate.h"
#include "umbra/device/pipeline/memory_tree.h"
#include "umbra/render/frontend/subdivision/dicing.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// What a session's estimate of one frame gives (Session::EstimateFrame).
struct FrameEstimate {
  // Each device's estimate of the frame
  // (include/umbra/device/pipeline/memory_estimate.h), in the order of the
  // devices, or the error with which the device estimated nothing.
  std::vector<
      std::expected<device::pipeline::MemoryEstimate, base::core::Error>>
      devices;
  // Where the stage shows the frame's prims, for the memory tree
  // (include/umbra/device/pipeline/memory_tree.h): the stage's default prim,
  // and the places of each instanced prototype. A prototype's places are
  // the paths of the instances of its outermost instancer, as the stage
  // names them, or that instancer's own path when it names none, as a
  // PointInstancer does.
  device::pipeline::StagePaths stage;
  // The paths of the prototypes that the sync diced, as the estimate names
  // them.
  std::vector<std::string> diced;
  // The dicing rate of the sync, which diced them.
  subdivision::Pixels<double> dicing_rate{1.0};
};

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
