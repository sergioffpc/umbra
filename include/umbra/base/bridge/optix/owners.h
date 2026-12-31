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

#include <atomic>
#include <cstdint>
#include <format>
#include <memory>
#include <utility>

#include "umbra/base/bridge/optix/errors.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::optix {

// What OptiX's disk cache held of the last module that a context looked up
// in it. OptiX compiles a module from its PTX only when the cache lacks it.
// The cache lies in the directory that OPTIX_CACHE_PATH names, and keeps the
// result for the GPU and the driver.
enum class CacheLookup : std::uint8_t {
  // The context looked up no module, as when the cache is off. A module
  // created then is compiled.
  kNone,
  // The cache held the module, so OptiX did not compile it.
  kHit,
  // The cache did not hold it, so OptiX compiled it.
  kMiss,
};

// An OptiX context on the current CUDA context. The context is destroyed
// with its owner, or by Destroy. It logs OptiX's warnings and errors as
// warnings, and its other messages at debug level. A destroy that fails in the
// destructor is logged as a warning.
//
// OptiX says through the same messages whether its disk cache held a module
// that the context creates. The context keeps the last answer
// (last_cache_lookup).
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

  // What the disk cache held of the last module that the context looked up
  // in it, or kNone before any, and for an owner that holds no context.
  [[nodiscard]] CacheLookup last_cache_lookup() const {
    return lookup_ == nullptr ? CacheLookup::kNone
                              : lookup_->load(std::memory_order_relaxed);
  }

 private:
  // Destroys `context`, and logs a failure.
  static void DestroyLogged(OptixDeviceContext context);

  // Takes ownership of `context`, which the owner destroys, and of `lookup`,
  // which the context's log callback writes.
  DeviceContext(OptixDeviceContext context,
                std::unique_ptr<std::atomic<CacheLookup>> lookup)
      : lookup_(std::move(lookup)), context_(context) {}

  // The last lookup, which the context's log callback writes from the thread
  // that creates a module. It lives on the heap, so that its address, which
  // the context holds, stays the same when the owner moves. It is declared
  // before `context_`, so that it outlives the context, which logs as it is
  // destroyed.
  std::unique_ptr<std::atomic<CacheLookup>> lookup_;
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
