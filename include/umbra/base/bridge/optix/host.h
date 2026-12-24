// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The calls that the GPU module makes into OptiX from the CPU, the host. They
// do three things:
// - compile umbra's GPU programs, and link them into a pipeline;
// - build acceleration structures, the trees of boxes in which a ray finds what
//   it meets;
// - launch the pipeline, which runs the programs on the GPU.
//
// src/device/gpu/backend/pipeline.h explains a pipeline, a program group and
// the shader binding table (SBT), and
// include/umbra/device/memory/accel_update.h acceleration structures.
//
// Each call fails with OptiX's message, and a call that succeeds formats no
// message (include/umbra/base/core/lazy_format.h). OptiX also writes messages
// while it compiles, and the bridge logs them at debug level. A launch and a
// build are queued on a CUDA stream, and the host does not wait for them
// (include/umbra/base/bridge/cuda/runtime.h). Part of the OptiX bridge
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).

#pragma once

#include <cuda.h>
#include <optix_types.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <span>

#include "umbra/base/bridge/optix/errors.h"
#include "umbra/base/bridge/optix/owners.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::optix {

// Each call fails with OptiX's message, "OptiX: <what>: <message> (<name>)".
// Each call takes `what` either made, as a core::LazyFormat, or as a format
// string and its arguments. It formats `what` only on failure.

// Compiles the module of `input`, PTX or OptiX-IR, on `context` for the
// context's GPU. `pipeline` holds the options the pipeline is linked with.
[[nodiscard]] Result<Module> CreateModule(
    OptixDeviceContext context, const OptixModuleCompileOptions& options,
    const OptixPipelineCompileOptions& pipeline, std::span<const char> input,
    const core::LazyFormat& what);

template <typename... Args>
// NOLINTNEXTLINE(readability-function-size): OptiX's and the format's args.
[[nodiscard]] Result<Module> CreateModule(
    OptixDeviceContext context, const OptixModuleCompileOptions& options,
    const OptixPipelineCompileOptions& pipeline, std::span<const char> input,
    std::format_string<Args...> what, const Args&... args) {
  return CreateModule(
      context, options, pipeline, input,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Creates on `context` the program groups that `descriptions` describe, one
// into each element of `groups`. `groups` has as many elements as
// `descriptions`. Even when the call fails, `groups` owns the groups OptiX
// made.
[[nodiscard]] Result<void> CreateProgramGroups(
    OptixDeviceContext context,
    std::span<const OptixProgramGroupDesc> descriptions,
    const OptixProgramGroupOptions& options, std::span<ProgramGroup> groups,
    const core::LazyFormat& what);

template <typename... Args>
// NOLINTNEXTLINE(readability-function-size): OptiX's and the format's args.
[[nodiscard]] Result<void> CreateProgramGroups(
    OptixDeviceContext context,
    std::span<const OptixProgramGroupDesc> descriptions,
    const OptixProgramGroupOptions& options, std::span<ProgramGroup> groups,
    std::format_string<Args...> what, const Args&... args) {
  return CreateProgramGroups(
      context, descriptions, options, groups,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Links `groups` into a pipeline on `context`, with OptiX's traversal.
[[nodiscard]] Result<Pipeline> CreatePipeline(
    OptixDeviceContext context, const OptixPipelineCompileOptions& options,
    const OptixPipelineLinkOptions& link,
    std::span<const OptixProgramGroup> groups, const core::LazyFormat& what);

template <typename... Args>
// NOLINTNEXTLINE(readability-function-size): OptiX's and the format's args.
[[nodiscard]] Result<Pipeline> CreatePipeline(
    OptixDeviceContext context, const OptixPipelineCompileOptions& options,
    const OptixPipelineLinkOptions& link,
    std::span<const OptixProgramGroup> groups, std::format_string<Args...> what,
    const Args&... args) {
  return CreatePipeline(
      context, options, link, groups,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// The call depths that a pipeline's stacks are sized for. OptiX sizes each
// thread's stack for the deepest chain of calls the programs make.
struct CallDepths {
  // The deepest nesting of optixTrace: 1 when only ray generation traces.
  unsigned trace = 0;
  // The deepest nesting of continuation callables.
  unsigned continuation_callable = 0;
  // The deepest nesting of direct callables called from ray generation,
  // miss and hit programs.
  unsigned direct_callable_from_state = 0;
  // The deepest nesting of direct callables called from intersection and
  // any-hit programs.
  unsigned direct_callable_from_traversal = 0;
  // The levels of the deepest path through the traversable graph.
  unsigned traversable_graph = 0;
};

// Sizes the stacks of `pipeline` for `depths`.
[[nodiscard]] Result<void> SetStackSizes(OptixPipeline pipeline,
                                         const CallDepths& depths,
                                         const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<void> SetStackSizes(OptixPipeline pipeline,
                                         const CallDepths& depths,
                                         std::format_string<Args...> what,
                                         const Args&... args) {
  return SetStackSizes(
      pipeline, depths,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// Writes the header of an SBT record of `group` into `header`. The header
// tells OptiX which program group the record runs. Fails when `header` has
// fewer than OPTIX_SBT_RECORD_HEADER_SIZE bytes.
[[nodiscard]] Result<void> PackHeader(OptixProgramGroup group,
                                      std::span<char> header,
                                      const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<void> PackHeader(OptixProgramGroup group,
                                      std::span<char> header,
                                      std::format_string<Args...> what,
                                      const Args&... args) {
  return PackHeader(
      group, header,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// The size of a launch: a grid of `width` × `height` × `depth` threads,
// one per launch index.
struct LaunchSize {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t depth = 0;
};

// A span of GPU memory: its address and its size. OptiX takes the size as
// a size_t of bytes.
struct DeviceMemory {
  // Where the memory begins, on the GPU.
  CUdeviceptr address = 0;
  // The memory's length.
  quantity::Bytes size{0};
};

// A launch of a pipeline: its launch parameters in GPU memory, its SBT and
// its size.
struct LaunchRequest {
  // The launch parameters, which OptiX copies into the programs' constant
  // memory. Their size must be the size the pipeline declares.
  DeviceMemory params;
  // Where the records of each kind of program are.
  OptixShaderBindingTable sbt{};
  // The grid of threads.
  LaunchSize size;
};

// Queues on `stream` the launch of `pipeline` that `request` describes. The
// call returns before the launch runs.
[[nodiscard]] Result<void> Launch(OptixPipeline pipeline, CUstream stream,
                                  const LaunchRequest& request,
                                  const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<void> Launch(OptixPipeline pipeline, CUstream stream,
                                  const LaunchRequest& request,
                                  std::format_string<Args...> what,
                                  const Args&... args) {
  return Launch(pipeline, stream, request,
                core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// The memory that a build of an acceleration structure needs, as OptiX
// computes it. OptiX gives each size as a size_t of bytes.
struct AccelMemory {
  // The memory the structure is built into.
  quantity::Bytes output{0};
  // The temporary memory of a build anew.
  quantity::Bytes temp{0};
  // The temporary memory of an update, which refits the structure in place.
  quantity::Bytes temp_update{0};
};

// The memory that a build of `inputs` with `options` needs.
[[nodiscard]] Result<AccelMemory> AccelMemoryUsage(
    OptixDeviceContext context, const OptixAccelBuildOptions& options,
    std::span<const OptixBuildInput> inputs, const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<AccelMemory> AccelMemoryUsage(
    OptixDeviceContext context, const OptixAccelBuildOptions& options,
    std::span<const OptixBuildInput> inputs, std::format_string<Args...> what,
    const Args&... args) {
  return AccelMemoryUsage(
      context, options, inputs,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// A build of an acceleration structure over `inputs`, with `options`. The
// build uses the temporary memory `temp` and writes into `output`.
struct AccelBuildRequest {
  // The build's flags, whether it builds anew or updates, and its motion.
  OptixAccelBuildOptions options;
  // What the structure is built over: triangles, custom primitives or
  // instances.
  std::span<const OptixBuildInput> inputs;
  // Scratch memory, free for other use once the build has run.
  DeviceMemory temp;
  // Where the structure is built, or the structure an update refits.
  DeviceMemory output;
  // The properties the build writes once it has run, such as the structure's
  // box, each into GPU memory of its own. None by default.
  std::span<const OptixAccelEmitDesc> emitted;
};

// Queues on `stream` the build that `request` describes, and returns the
// structure's handle. The handle is valid at once, before the build runs.
// Work queued after the build on `stream` sees the built structure.
[[nodiscard]] Result<OptixTraversableHandle> AccelBuild(
    OptixDeviceContext context, CUstream stream,
    const AccelBuildRequest& request, const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<OptixTraversableHandle> AccelBuild(
    OptixDeviceContext context, CUstream stream,
    const AccelBuildRequest& request, std::format_string<Args...> what,
    const Args&... args) {
  return AccelBuild(
      context, stream, request,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

// The handle of the traversable of `type` at `pointer`, in GPU memory. An
// instance points to a motion transform through such a handle, since a
// motion transform is not built.
[[nodiscard]] Result<OptixTraversableHandle> TraversableHandle(
    OptixDeviceContext context, CUdeviceptr pointer, OptixTraversableType type,
    const core::LazyFormat& what);

template <typename... Args>
[[nodiscard]] Result<OptixTraversableHandle> TraversableHandle(
    OptixDeviceContext context, CUdeviceptr pointer, OptixTraversableType type,
    std::format_string<Args...> what, const Args&... args) {
  return TraversableHandle(
      context, pointer, type,
      core::LazyFormat(what.get(), std::make_format_args(args...)));
}

}  // namespace umbra::base::bridge::optix

UMBRA_ASSUME_NONNULL_END
