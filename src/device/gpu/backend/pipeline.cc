// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU's OptiX pipeline is made and launched. pipeline.h explains the
// programs, the graph that rays walk, and how a hit picks a record of the SBT.
//
// 1. Compile the PTX of wavefront.cu into a module, OptiX's name for a piece of
//    compiled programs. The options say what the programs need:
//    - motion blur, so that rays carry a time;
//    - any traversable graph, since a GAS may sit under a motion transform or
//      not;
//    - two payload values and three attribute values;
//    - triangles and custom primitives.
// 2. Create a program group per SBT record:
//    a. a ray generation program per stage of the wavefront (paths.h);
//    b. the miss program;
//    c. the hit group of triangles, a closest-hit program only, since the RT
//       cores test triangles;
//    d. the hit group of the lights' shapes, an intersection and a closest-hit
//       program.
// 3. Link the groups into a pipeline. Only the ray generation programs call
//    optixTrace, so a trace never starts inside another. Size the stacks, the
//    memory that each thread keeps its calls in, for that one level, and for a
//    traversable graph three levels deep.
// 4. Pack an SBT record per group, a header without data, and upload the
//    records together. Point the SBT's miss and hit entries at them.
// 5. A launch hands OptiX the launch parameters, already in the GPU's memory,
//    the SBT with the ray generation record of its stage, and the grid's size.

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

#include "accounts.h"
#include "launch.h"
#include "support.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/optix/host.h"
#include "umbra/base/bridge/optix/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"

namespace umbra::device::gpu::backend {

using base::bridge::cuda::DeviceBuffer;

// The PTX of wavefront.cu, as text, not NUL-terminated. The build embeds
// it into the module through umbra_add_optix_programs (cmake/UmbraCuda.cmake).
// The driver compiles it for the GPU it runs on.
std::span<const char> WavefrontPrograms();

namespace {

// Whether the programs were compiled for source-level debugging
// (UMBRA_GPU_DEVICE_DEBUG). OptiX then compiles them unoptimized, with full
// debug information, so that a debugger can step through them.
constexpr bool kDeviceDebug = UMBRA_GPU_DEVICE_DEBUG == 1;

// The 32-bit payload registers of a ray, as the stages of wavefront.cu
// trace it:
// - the path's slot, where a closest-hit program writes the hit;
// - whether the ray met something.
constexpr int kPayloadValues = 2;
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
// - the launch parameters in the `params` constant of wavefront.cu.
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

// The module of the path tracer's programs, compiled from their PTX on the
// GPU of `context`. It is optimized, or compiled for debugging.
Result<base::bridge::optix::Module> CreateModule(OptixDeviceContext context) {
  OptixModuleCompileOptions options{};
  options.maxRegisterCount = OPTIX_COMPILE_DEFAULT_MAX_REGISTER_COUNT;
  options.optLevel = kDeviceDebug ? OPTIX_COMPILE_OPTIMIZATION_LEVEL_0
                                  : OPTIX_COMPILE_OPTIMIZATION_DEFAULT;
  options.debugLevel = kDeviceDebug ? OPTIX_COMPILE_DEBUG_LEVEL_FULL
                                    : OPTIX_COMPILE_DEBUG_LEVEL_MINIMAL;
  return base::bridge::optix::CreateModule(context, options, PipelineOptions(),
                                           WavefrontPrograms(),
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

// The description of the ray generation program group of `module`'s
// program `entry`.
OptixProgramGroupDesc RayGeneration(OptixModule module,
                                    const char* const entry) {
  return {
      .kind = OPTIX_PROGRAM_GROUP_KIND_RAYGEN,
      .flags = OPTIX_PROGRAM_GROUP_FLAGS_NONE,
      .raygen = {.module = module, .entryFunctionName = entry},
  };
}

// The descriptions of the program groups, in the order of kProgramGroups.
std::array<OptixProgramGroupDesc, kProgramGroups> GroupDescriptions(
    OptixModule module) {
  return {
      RayGeneration(module, "__raygen__wave"),
      RayGeneration(module, "__raygen__camera"),
      RayGeneration(module, "__raygen__intersect"),
      RayGeneration(module, "__raygen__shade"),
      RayGeneration(module, "__raygen__shadow"),
      RayGeneration(module, "__raygen__finish"),
      RayGeneration(module, "__raygen__gather"),
      OptixProgramGroupDesc{
          .kind = OPTIX_PROGRAM_GROUP_KIND_MISS,
          .flags = OPTIX_PROGRAM_GROUP_FLAGS_NONE,
          .miss =
              {
                  .module = module,
                  .entryFunctionName = "__miss__wavefront",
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
// its stacks. maxTraceDepth is 1: the ray generation programs call
// optixTrace, and no hit or miss program does. OptiX sizes the stacks from how
// deep the calls go: one level of tracing, no callable programs (functions that
// programs look up in the SBT), and the depth of the traversable graph.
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

// The bytes from one SBT record to the next.
constexpr CUdeviceptr kStride = sizeof(Record);

// The SBT of the records at `address`, in the order of kProgramGroups. The
// ray generation records come first, one per stage; the SBT names the
// first. Then comes one miss record. The two hit records follow, at the
// indices that a hit selects with its instance's SBT offset.
OptixShaderBindingTable TableOf(CUdeviceptr address) {
  OptixShaderBindingTable sbt{};
  sbt.raygenRecord = address;
  sbt.missRecordBase = address + (kStages * kStride);
  sbt.missRecordStrideInBytes = static_cast<unsigned>(kStride);
  sbt.missRecordCount = 1;
  sbt.hitgroupRecordBase = address + ((kStages + 1) * kStride);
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
            // The records launch the paths' stages.
            return DeviceBuffer::UploadOf(
                std::span<const Record>(records),
                AccountOf(contract::metric::MemoryKind::kPaths), stream);
          });
  if (!built.has_value()) {
    return std::unexpected(built.error());
  }
  made.records_ = *std::move(built);
  // The SBT holds the records' address, known only once they are uploaded.
  made.sbt_ = TableOf(made.records_.address());
  return made;
}

base::quantity::Bytes Pipeline::RecordBytes() {
  return base::quantity::BytesOf<Record>(kProgramGroups);
}

Result<void> Pipeline::Launch(Stage stage, CUdeviceptr params,
                              std::uint32_t width, std::uint32_t height,
                              cudaStream_t stream) const {
  OptixShaderBindingTable sbt = sbt_;
  sbt.raygenRecord += std::to_underlying(stage) * kStride;
  return base::bridge::optix::Launch(
      pipeline_.get(), stream,
      {
          .params =
              {
                  .address = params,
                  .size = base::quantity::BytesOf<LaunchParams>(1),
              },
          .sbt = sbt,
          .size = {.width = width, .height = height, .depth = 1},
      },
      "cannot launch the programs");
}

}  // namespace umbra::device::gpu::backend
