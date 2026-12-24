// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Owners of OptiX's objects. A context stands for one GPU in OptiX. The
// modules, program groups and pipelines are what is compiled for it: the
// programs that the GPU runs for a ray. src/device/gpu/backend/pipeline.h
// explains them. An owner destroys what it holds when it goes
// (include/umbra/base/core/handle_owner.h). Part of the OptiX bridge
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <optix_types.h>

#include <format>

#include "umbra/base/bridge/optix/errors.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::optix {

// An OptiX context on the current CUDA context. The context is destroyed
// with its owner, or by Destroy. It logs OptiX's warnings and errors as
// warnings. A destroy that fails in the destructor is logged as a warning.
class UMBRA_OWNER DeviceContext {
 public:
  DeviceContext() = default;

  // Creates a context on the current CUDA context, which the CUDA runtime
  // made for the current GPU. Only a failure formats `what`.
  [[nodiscard]] static Result<DeviceContext> Create(
      const core::LazyFormat& what);

  // As above, and formats `what` with `args` only when it fails.
  template <typename... Args>
  [[nodiscard]] static Result<DeviceContext> Create(
      std::format_string<Args...> what, const Args&... args) {
    return Create(core::LazyFormat(what.get(), std::make_format_args(args...)));
  }

  // Destroys the context now, if the owner holds one, and fails as OptiX
  // does. Only a failure formats `what`.
  [[nodiscard]] Result<void> Destroy(const core::LazyFormat& what);

  // As above, and formats `what` with `args` only when it fails.
  template <typename... Args>
  [[nodiscard]] Result<void> Destroy(std::format_string<Args...> what,
                                     const Args&... args) {
    return Destroy(
        core::LazyFormat(what.get(), std::make_format_args(args...)));
  }

  // The context, which the owner must hold.
  [[nodiscard]] OptixDeviceContext get() const { return context_.get(); }

 private:
  // Destroys `context`, and logs a failure.
  static void DestroyLogged(OptixDeviceContext context);

  // Takes ownership of `context`, which the owner destroys.
  explicit DeviceContext(OptixDeviceContext context) : context_(context) {}

  // The context, destroyed with its owner.
  core::HandleOwner<OptixDeviceContext, &DeviceContext::DestroyLogged> context_;
};

// The destroyers of the objects compiled on a context. They ignore a
// failure, since nothing is left to do with an object OptiX cannot destroy.
void DestroyModule(OptixModule module);
void DestroyProgramGroup(OptixProgramGroup group);
void DestroyPipeline(OptixPipeline pipeline);

// A module, a program group and a pipeline, destroyed with their owner.
using Module = core::HandleOwner<OptixModule, DestroyModule>;
using ProgramGroup = core::HandleOwner<OptixProgramGroup, DestroyProgramGroup>;
using Pipeline = core::HandleOwner<OptixPipeline, DestroyPipeline>;

}  // namespace umbra::base::bridge::optix

UMBRA_ASSUME_NONNULL_END
