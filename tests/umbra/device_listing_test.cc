// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the object of `umbra devices --json` (apps/umbra/device_listing.h).
// The tests make up the hardware of a machine, so the object can be written
// out by hand. They check that:
// - a machine of two CPU nodes and two GPUs, one of them too old, gets the
//   members of the devices, of the unusable GPUs, of each CPU node with its
//   caches, of each GPU with its usability, and the driver's version;
// - a machine whose GPUs umbra could not look for has no GPU and no driver,
//   and says why.

#include "device_listing.h"

#include <gtest/gtest.h>

#include <expected>
#include <optional>
#include <string>

#include "devices.h"
#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/machine/cpu_topology.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::identity::CudaOrdinal;
using ::umbra::base::identity::NumaNode;
using ::umbra::base::machine::CacheDepth;
using ::umbra::base::machine::CacheInstanceCount;
using ::umbra::base::machine::CacheLevel;
using ::umbra::base::machine::CacheType;
using ::umbra::base::machine::CoreCount;
using ::umbra::base::machine::CoreGroup;
using ::umbra::base::machine::CpuCount;
using ::umbra::base::machine::CpuNode;
using ::umbra::base::quantity::Bytes;
using ::umbra::device::gpu::ComputeCapability;
using ::umbra::device::gpu::GpuDevice;
using ::umbra::device::gpu::GpuDevices;
using ::umbra::device::gpu::GpuUsability;
using ::umbra::devices::Hardware;
using ::umbra::devices::HardwareObject;

// A CPU node of 32 cores and 64 threads with 128 GiB: each core has 32 KiB
// of L1d, and each 8 cores share 32 MiB of L3.
CpuNode NodeOf(NumaNode node) {
  return {
      .node = node,
      .model = "AMD EPYC 9354",
      .cores = CoreCount(32),
      .threads = CpuCount(64),
      .memory_bytes = Bytes(128ULL << 30U),
      .cache_line_bytes = Bytes(64),
      .core_groups = {CoreGroup{
          .cores = CoreCount(32),
          .caches =
              {
                  CacheLevel{
                      .level = CacheDepth{1},
                      .type = CacheType::kData,
                      .size_bytes = Bytes(32ULL << 10U),
                      .cores_per_instance = CoreCount(1),
                      .instances = CacheInstanceCount(32),
                  },
                  CacheLevel{
                      .level = CacheDepth{3},
                      .type = CacheType::kUnified,
                      .size_bytes = Bytes(32ULL << 20U),
                      .cores_per_instance = CoreCount(8),
                      .instances = CacheInstanceCount(4),
                  },
              },
      }},
  };
}

// The serialized object of `hardware`.
std::string LineOf(const Hardware& hardware) {
  const auto line = base::bridge::json::Serialize(HardwareObject(hardware));
  EXPECT_TRUE(line.has_value());
  return line.value_or("");
}

TEST(HardwareObjectTest, HoldsTheCpuNodesTheGpusAndTheDriver) {
  const Hardware hardware{
      .cpus = {NodeOf(NumaNode{0}), NodeOf(NumaNode{1})},
      .gpus =
          GpuDevices{
              .gpus =
                  {
                      GpuDevice{
                          .ordinal = CudaOrdinal{0},
                          .usability = GpuUsability::kUsable,
                          .name = "NVIDIA RTX PRO 6000",
                          .capability =
                              ComputeCapability{.major = 12, .minor = 0},
                          .memory_bytes = Bytes(96ULL << 30U),
                          .numa_node = NumaNode{1},
                      },
                      GpuDevice{
                          .ordinal = CudaOrdinal{1},
                          .usability = GpuUsability::kTooOld,
                          .name = "NVIDIA RTX 6000 Ada",
                          .capability =
                              ComputeCapability{.major = 8, .minor = 9},
                          .memory_bytes = Bytes(48ULL << 30U),
                          .numa_node = std::nullopt,
                      },
                  },
              .driver_version = "580.82",
              .cuda_driver_version = {},
              .optix_version = {},
              .optix_error = "",
          },
      .cpu_isa = "AVX2",
      .embree_isa = "AVX2",
      .osl_batch_width = 8,
  };

  EXPECT_EQ(
      LineOf(hardware),
      R"({"devices":[{"name":"cpu0","kind":"cpu"},{"name":"cpu1","kind":"cpu"},)"
      R"({"name":"gpu0","kind":"gpu"}],)"
      R"("unusable_gpus":[{"name":"NVIDIA RTX 6000 Ada",)"
      R"("reason":"older than sm_120"}],)"
      R"("gpu_error":null,)"
      R"("cpus":[{"name":"cpu0","model":"AMD EPYC 9354","numa_node":0,)"
      R"("cores":32,"threads":64,"memory_bytes":137438953472,)"
      R"("cache_line_bytes":64,"core_groups":[{"cores":32,"caches":[)"
      R"({"name":"L1d","size_bytes":32768,"cores_per_instance":1,)"
      R"("instances":32},)"
      R"({"name":"L3","size_bytes":33554432,"cores_per_instance":8,)"
      R"("instances":4}]}]},)"
      R"({"name":"cpu1","model":"AMD EPYC 9354","numa_node":1,)"
      R"("cores":32,"threads":64,"memory_bytes":137438953472,)"
      R"("cache_line_bytes":64,"core_groups":[{"cores":32,"caches":[)"
      R"({"name":"L1d","size_bytes":32768,"cores_per_instance":1,)"
      R"("instances":32},)"
      R"({"name":"L3","size_bytes":33554432,"cores_per_instance":8,)"
      R"("instances":4}]}]}],)"
      R"("gpus":[{"name":"gpu0","ordinal":0,"product":"NVIDIA RTX PRO 6000",)"
      R"("compute_capability":"12.0","memory_bytes":103079215104,)"
      R"("numa_node":1,"usable":true,"reason":null},)"
      R"({"name":null,"ordinal":1,"product":"NVIDIA RTX 6000 Ada",)"
      R"("compute_capability":"8.9","memory_bytes":51539607552,)"
      R"("numa_node":null,"usable":false,"reason":"older than sm_120"}],)"
      R"("driver":"580.82"})");
}

TEST(HardwareObjectTest, SaysWhyItHasNoGpus) {
  const Hardware hardware{
      .cpus = {},
      .gpus = std::unexpected(
          Error(ErrorCode::kUnavailable, "the NVIDIA driver is missing")),
      .cpu_isa = "AVX2",
      .embree_isa = "AVX2",
      .osl_batch_width = 8,
  };

  EXPECT_EQ(LineOf(hardware), R"({"devices":[],"unusable_gpus":[],)"
                              R"("gpu_error":"the NVIDIA driver is missing",)"
                              R"("cpus":[],"gpus":[],"driver":null})");
}

}  // namespace
}  // namespace umbra::umbra
