// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU's OptiX pipeline is made and launched. The pipeline's programs
// trace through the IAS, motion transforms and GASes. See pipeline.h for how
// OptiX traces a ray and picks a record of the SBT.
//
// 1. Compile the PTX of placeholder.cu into a module, with the pipeline's
//    compile options:
//    - motion blur on;
//    - any traversable graph;
//    - eight payload values and three attribute values;
//    - triangles and custom primitives.
// 2. Create a program group per entry point:
//    a. the ray generation;
//    b. the miss;
//    c. the hit group of triangles, a closest-hit program only, since the
//       RT cores intersect triangles;
//    d. the hit group of the lights' shapes, an intersection and a
//       closest-hit program.
// 3. Link the groups into a pipeline that traces one level deep. Only the
//    ray generation program traces. Size the stacks for that, and for a
//    traversable graph three levels deep.
// 4. Pack a header-only SBT record per group, and upload the records
//    together. Point the SBT's ray generation, miss and hit-group entries at
//    them.
// 5. A launch hands OptiX the launch parameters, already in the GPU's
//    memory, the SBT and the grid's size.

#include "pipeline.h"

#include <driver_types.h>
#include <optix_types.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <ranges>
#include <span>
#include <utility>

#include "launch.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/optix/host.h"
#include "umbra/base/bridge/optix/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::DeviceBuffer;

// The PTX of placeholder.cu, as text, not NUL-terminated. The build embeds
// it into the module through umbra_add_optix_programs (cmake/UmbraCuda.cmake).
// The driver compiles it for the GPU it runs on.
std::span<const char> PlaceholderPrograms();

namespace {

// Whether the programs were compiled for source-level debugging
// (UMBRA_GPU_DEVICE_DEBUG). OptiX then compiles them unoptimized, with full
// debug information, so that a debugger can step through them.
constexpr bool kDeviceDebug = UMBRA_GPU_DEVICE_DEBUG == 1;

// The 32-bit payload registers of a ray, as TraceRay of placeholder.cu reads
// them:
// - the ray parameter t of the hit;
// - the three components of the hit's normal;
// - the three components of its base color;
// - the kind of that color.
constexpr int kPayloadValues = 8;
// The 32-bit attribute registers of a light shape's hit: the three
// components of its normal in the light's space. The intersection program
// hands them to the closest-hit program.
constexpr int kAttributeValues = 3;
// The deepest path through the traversable graph: the IAS, a motion
// transform and a GAS.
constexpr unsigned kTraversableGraphDepth = 3;

// The options that compile the module and link the pipeline. Both must use
// the same options:
// - motion blur, so that rays carry a time;
// - any graph, since a GAS sits under the IAS directly or under a motion
//   transform;
// - triangles and custom primitives;
// - the launch parameters in the `params` constant of placeholder.cu.
// Exceptions are off. They would check stack overflows and invalid
// traversables, at a cost on every ray.
OptixPipelineCompileOptions PipelineOptions() {
  OptixPipelineCompileOptions options{};
  options.usesMotionBlur = 1;
  options.traversableGraphFlags = OPTIX_TRAVERSABLE_GRAPH_FLAG_ALLOW_ANY;
  options.numPayloadValues = kPayloadValues;
  options.numAttributeValues = kAttributeValues;
  options.exceptionFlags = OPTIX_EXCEPTION_FLAG_NONE;
  options.pipelineLaunchParamsVariableName = "params";
  options.pipelineLaunchParamsSizeInBytes = sizeof(LaunchParams);
  options.usesPrimitiveTypeFlags =
      static_cast<unsigned>(OPTIX_PRIMITIVE_TYPE_FLAGS_TRIANGLE) |
      static_cast<unsigned>(OPTIX_PRIMITIVE_TYPE_FLAGS_CUSTOM);
  return options;
}

// The module of the placeholder integrator's programs, compiled from their
// PTX on the GPU of `context`. It is optimized, or compiled for debugging.
Result<base::bridge::optix::Module> CreateModule(OptixDeviceContext context) {
  OptixModuleCompileOptions options{};
  options.maxRegisterCount = OPTIX_COMPILE_DEFAULT_MAX_REGISTER_COUNT;
  options.optLevel = kDeviceDebug ? OPTIX_COMPILE_OPTIMIZATION_LEVEL_0
                                  : OPTIX_COMPILE_OPTIMIZATION_DEFAULT;
  options.debugLevel = kDeviceDebug ? OPTIX_COMPILE_DEBUG_LEVEL_FULL
                                    : OPTIX_COMPILE_DEBUG_LEVEL_MINIMAL;
  return base::bridge::optix::CreateModule(context, options, PipelineOptions(),
                                           PlaceholderPrograms(),
                                           "cannot compile the programs");
}

// The description of a hit group of `module`'s closest-hit program
// `closest_hit` and intersection program `intersection`. A null
// `intersection` leaves the intersection to OptiX, as the triangles' hit
// group does. No hit group has an any-hit program, so every candidate hit is
// accepted.
OptixProgramGroupDesc HitGroup(OptixModule module,
                               const char* const closest_hit,
                               const char* UMBRA_NULLABLE intersection) {
  return {
      .kind = OPTIX_PROGRAM_GROUP_KIND_HITGROUP,
      .flags = OPTIX_PROGRAM_GROUP_FLAGS_NONE,
      .hitgroup =
          {
              .moduleCH = module,
              .entryFunctionNameCH = closest_hit,
              .moduleAH = nullptr,
              .entryFunctionNameAH = nullptr,
              .moduleIS = intersection == nullptr ? nullptr : module,
              .entryFunctionNameIS = intersection,
          },
  };
}

// The descriptions of the program groups, in the order of kProgramGroups.
std::array<OptixProgramGroupDesc, kProgramGroups> GroupDescriptions(
    OptixModule module) {
  return {
      OptixProgramGroupDesc{
          .kind = OPTIX_PROGRAM_GROUP_KIND_RAYGEN,
          .flags = OPTIX_PROGRAM_GROUP_FLAGS_NONE,
          .raygen =
              {
                  .module = module,
                  .entryFunctionName = "__raygen__placeholder",
              },
      },
      OptixProgramGroupDesc{
          .kind = OPTIX_PROGRAM_GROUP_KIND_MISS,
          .flags = OPTIX_PROGRAM_GROUP_FLAGS_NONE,
          .miss =
              {
                  .module = module,
                  .entryFunctionName = "__miss__placeholder",
              },
      },
      HitGroup(module, "__closesthit__triangle", nullptr),
      HitGroup(module, "__closesthit__light", "__intersection__light_shape"),
  };
}

// Creates the program groups of `module` on `context` into `owned`, in the
// order of kProgramGroups. The groups it created stay in `owned` even when it
// fails, and are destroyed with `owned`.
Result<void> CreateGroups(
    OptixDeviceContext context, OptixModule module,
    std::array<base::bridge::optix::ProgramGroup, kProgramGroups>& owned) {
  const auto descriptions = GroupDescriptions(module);
  return base::bridge::optix::CreateProgramGroups(
      context, descriptions, OptixProgramGroupOptions{}, owned,
      "cannot create the program groups");
}

// Links the program groups `owned` into a pipeline on `context`, and sizes
// its stacks. maxTraceDepth is 1: the ray generation program calls
// optixTrace, and no hit or miss program does. The stacks are sized from the
// call depths: one level of tracing, no callable programs, and the depth of
// the traversable graph.
Result<base::bridge::optix::Pipeline> CreatePipeline(
    OptixDeviceContext context,
    const std::array<base::bridge::optix::ProgramGroup, kProgramGroups>&
        owned) {
  std::array<OptixProgramGroup, kProgramGroups> groups{};
  std::ranges::transform(owned, groups.begin(),
                         [](const base::bridge::optix::ProgramGroup& group) {
                           return group.get();
                         });
  OptixPipelineLinkOptions link{};
  link.maxTraceDepth = 1;
  return base::bridge::optix::CreatePipeline(context, PipelineOptions(), link,
                                             groups, "cannot link the pipeline")
      .and_then([&](base::bridge::optix::Pipeline pipeline)
                    -> Result<base::bridge::optix::Pipeline> {
        return base::bridge::optix::SetStackSizes(
                   pipeline.get(),
                   {
                       .trace = 1,
                       .continuation_callable = 0,
                       .direct_callable_from_state = 0,
                       .direct_callable_from_traversal = 0,
                       .traversable_graph = kTraversableGraphDepth,
                   },
                   "cannot size the pipeline's stacks")
            .transform([&] { return std::move(pipeline); });
      });
}

// An SBT record with no data: its header only, which names its program
// group. Records are OPTIX_SBT_RECORD_ALIGNMENT-aligned, and their stride is
// their size. So an array of them is a valid SBT table.
struct alignas(OPTIX_SBT_RECORD_ALIGNMENT) Record {
  std::array<char, OPTIX_SBT_RECORD_HEADER_SIZE> header{};
};

// The records of `groups`, one each, in their order. OptiX writes the
// header that identifies each group.
Result<std::array<Record, kProgramGroups>> PackRecords(
    const std::array<base::bridge::optix::ProgramGroup, kProgramGroups>&
        groups) {
  std::array<Record, kProgramGroups> records{};
  for (auto [group, record] : std::views::zip(groups, records)) {
    if (auto packed = base::bridge::optix::PackHeader(
            group.get(), record.header, "cannot pack an SBT record");
        !packed.has_value()) {
      return std::unexpected(packed.error());
    }
  }
  return records;
}

// The SBT of the records at `address`, in the order of kProgramGroups. The
// ray generation record comes first, then one miss record. The two hit
// records follow, at the indices that a hit selects with its instance's SBT
// offset.
OptixShaderBindingTable TableOf(CUdeviceptr address) {
  constexpr CUdeviceptr kStride = sizeof(Record);
  OptixShaderBindingTable sbt{};
  sbt.raygenRecord = address;
  sbt.missRecordBase = address + kStride;
  sbt.missRecordStrideInBytes = static_cast<unsigned>(kStride);
  sbt.missRecordCount = 1;
  sbt.hitgroupRecordBase = address + (2 * kStride);
  sbt.hitgroupRecordStrideInBytes = static_cast<unsigned>(kStride);
  sbt.hitgroupRecordCount = 2;
  return sbt;
}

}  // namespace

Result<Pipeline> Pipeline::Create(OptixDeviceContext context,
                                  cudaStream_t stream) {
  // Steps 1 to 4. The module is made first, as the groups refer to it. Each
  // later step keeps what it made in `made`, so that a failure destroys
  // everything made before it.
  Pipeline made;
  auto module = CreateModule(context);
  if (!module.has_value()) {
    return std::unexpected(module.error());
  }
  made.module_ = *std::move(module);
  auto built =
      CreateGroups(context, made.module_.get(), made.groups_)
          .and_then([&] { return CreatePipeline(context, made.groups_); })
          .and_then([&](base::bridge::optix::Pipeline pipeline) {
            made.pipeline_ = std::move(pipeline);
            return PackRecords(made.groups_);
          })
          .and_then([&](const std::array<Record, kProgramGroups>& records) {
            return DeviceBuffer::UploadOf(std::span<const Record>(records),
                                          stream);
          });
  if (!built.has_value()) {
    return std::unexpected(built.error());
  }
  made.records_ = *std::move(built);
  // The SBT holds the records' address, known only once they are uploaded.
  made.sbt_ = TableOf(made.records_.address());
  return made;
}

Result<void> Pipeline::Launch(CUdeviceptr params, std::uint32_t width,
                              std::uint32_t height, std::uint32_t depth,
                              cudaStream_t stream) const {
  return base::bridge::optix::Launch(
      pipeline_.get(), stream,
      {
          .params =
              {
                  .address = params,
                  .size = base::quantity::BytesOf<LaunchParams>(1),
              },
          .sbt = sbt_,
          .size = {.width = width, .height = height, .depth = depth},
      },
      "cannot launch the programs");
}

}  // namespace umbra::device::gpu::backend
