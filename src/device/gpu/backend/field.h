// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A GPU's copy of the guiding field of a frame: where light comes from in each
// part of the scene, which the bounces of its paths follow
// (include/umbra/render/backend/integrator/guided_bsdf.h). What a guiding
// field is belongs to include/umbra/render/backend/guiding/guiding_field.h.
//
// The GPU reads the field on the hot path, from its own memory
// (docs/adr/0013-devices-render-from-their-own-memory.md). So the device
// copies each of the field's four arrays into a buffer of its own, and then
// a GuidingField whose views point into those buffers. A program reads that
// GuidingField by its address in the launch's parameters (launch.h), and
// calls the single-source reader on it, as a CPU device does on its own
// copy.
//
// The field's buffers count with the films, as the tables that the samples
// are drawn with do on every device
// (include/umbra/contract/metric/commit_figures.h).

#pragma once

#include <driver_types.h>

#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/backend/guiding/guiding_field.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

// The guiding field that a GPU holds, in its own memory. Empty when the GPU
// holds none.
class HeldField {
 public:
  // A copy of `field`, whose arrays lie in host memory, uploaded on
  // `stream`. It waits for the upload, so `field` may end once it returns.
  // Fails when the GPU has not the memory, or an upload fails.
  [[nodiscard]] static Result<HeldField> Upload(
      const render::backend::guiding::GuidingField& field, cudaStream_t stream);

  // No field.
  HeldField() = default;

  // The address of the GuidingField in the GPU's memory, which views the
  // GPU's copies of the arrays, or 0 for no field.
  [[nodiscard]] CUdeviceptr address() const { return view_.address(); }

 private:
  // The copies of the field's nodes, regions, neighbours and lobes.
  base::bridge::cuda::DeviceBuffer nodes_;
  base::bridge::cuda::DeviceBuffer regions_;
  base::bridge::cuda::DeviceBuffer neighbours_;
  base::bridge::cuda::DeviceBuffer lobes_;
  // The GuidingField that views them.
  base::bridge::cuda::DeviceBuffer view_;
};

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
