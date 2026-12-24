// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks that a GPU device refuses a faulty commit with the message that a CPU
// device gives (include/umbra/device/memory/held_prims.h).
//
// A commit names each prim by an id. An id may be wrong: it may remove a prim
// that the device does not hold, or add one whose place is taken. A device that
// went on would render the wrong prim, so it fails the commit. Every device has
// to fail it in the same words, or the message would depend on the hardware.
//
// Each change set of tests/device/validation/faulty_change_sets.h must fail a
// fresh device of each kind with the message written out there. Both kinds
// apply the ids of every kind of prim, textures included, by the rules of
// include/umbra/device/memory/id_table.h. Only the message crosses from the GPU
// module to the loader (include/umbra/device/gpu/module_abi.h), so the two
// errors' codes are not compared.

#include <gtest/gtest.h>

#include <memory>
#include <utility>

#include "../validation/faulty_change_sets.h"
#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/identity/identity.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::device::gpu {
namespace {

// Makes a device on the first GPU the module describes. Returns none when
// that GPU is not usable, or the device cannot be made.
std::unique_ptr<pipeline::Device> UsableGpu(const Module& module) {
  const auto gpus = module.DescribeDevices();
  if (!gpus.has_value() || gpus->gpus.empty() ||
      gpus->gpus.front().usability != GpuUsability::kUsable) {
    return nullptr;
  }
  auto created = module.CreateDevice(gpus->gpus.front().ordinal);
  return created.has_value() ? *std::move(created) : nullptr;
}

// A GPU device words an id fault as a CPU device does. Each faulty change
// set fails a fresh GPU device and a fresh CPU device with the same
// message, the one written out for the case.
TEST(GpuIdFaultTest, FailsAFaultyChangeSetAsTheCpuDeviceDoes) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  if (UsableGpu(*module) == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  ASSERT_TRUE(base::bridge::embree::Initialize().has_value());
  for (const validation::testing::FaultyChangeSet& faulty :
       validation::testing::kFaultyChangeSets) {
    SCOPED_TRACE(faulty.name);
    const std::unique_ptr<pipeline::Device> gpu = UsableGpu(*module);
    ASSERT_NE(gpu, nullptr);
    cpu::CpuDevice cpu(base::identity::NumaNode{0});
    const auto on_gpu = gpu->Commit(faulty.changes);
    const auto on_cpu = cpu.Commit(faulty.changes);
    ASSERT_FALSE(on_gpu.has_value());
    ASSERT_FALSE(on_cpu.has_value());
    EXPECT_EQ(on_gpu.error().message(), faulty.message);
    EXPECT_EQ(on_gpu.error().message(), on_cpu.error().message());
  }
}

}  // namespace
}  // namespace umbra::device::gpu
