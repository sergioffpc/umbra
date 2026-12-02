// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks that a GPU device, loaded through the GPU module, fails a commit
// whose ids do not apply with the message a CPU device fails it with
// (include/umbra/device/held_prims.h). It is right when each change set of
// tests/device/faulty_change_sets.h fails a fresh device of each kind with
// the message written out there: both apply the ids of every kind,
// textures included, by the rules of include/umbra/device/id_table.h, and
// word the first that does not apply alike. Only the message crosses the
// module's ABI (include/umbra/device/gpu/module_abi.h), so the codes of
// the two errors are not compared.

#include <gtest/gtest.h>

#include <memory>
#include <utility>

#include "../faulty_change_sets.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/ext/embree/embree.h"

namespace umbra::device::gpu {
namespace {

// A device on the first GPU the module describes, or none when it is not
// usable or cannot be made.
std::unique_ptr<device::Device> UsableGpu(const Module& module) {
  const auto gpus = module.DescribeDevices();
  if (!gpus.has_value() || gpus->gpus.empty() ||
      gpus->gpus.front().usability != GpuUsability::kUsable) {
    return nullptr;
  }
  auto created = module.CreateDevice(gpus->gpus.front().ordinal);
  return created.has_value() ? *std::move(created) : nullptr;
}

// Each faulty change set fails a fresh GPU device and a fresh CPU device
// with the same message, the one written out for the case.
TEST(GpuIdFaultTest, FailsAFaultyChangeSetAsTheCpuDeviceDoes) {
  auto module = Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  if (UsableGpu(*module) == nullptr) {
    GTEST_SKIP() << "no usable GPU";
  }
  ASSERT_TRUE(ext::embree::Initialize().has_value());
  for (const device::testing::FaultyChangeSet& faulty :
       device::testing::kFaultyChangeSets) {
    SCOPED_TRACE(faulty.name);
    const std::unique_ptr<device::Device> gpu = UsableGpu(*module);
    ASSERT_NE(gpu, nullptr);
    device::cpu::CpuDevice cpu(0);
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
