// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the kinds of device and of the name each device goes by (see
// include/umbra/contract/metric/device_kind.h).
//
// The names are right when two things hold:
// - a kind's name is "cpu" or "gpu", as the reports write it;
// - a device's name is its kind's name, then its index: the NUMA node of a
//   CPU device, and the CUDA ordinal of a GPU device.
// Then a device's name starts with its kind, and no two devices of a machine
// share a name.

#include "umbra/contract/metric/device_kind.h"

#include <gtest/gtest.h>

#include "umbra/base/identity/identity.h"

namespace umbra::contract::metric {
namespace {

// Whether a `T` names a device.
template <typename T>
concept NamesADevice = requires(T value) { DeviceName(value); };

// A NUMA node names a CPU device, and a CUDA ordinal a GPU device. A raw
// number is neither, so it names no device.
static_assert(NamesADevice<base::identity::NumaNode>);
static_assert(NamesADevice<base::identity::CudaOrdinal>);
static_assert(!NamesADevice<int>);
static_assert(!NamesADevice<base::identity::RenderNodeId>);

// The kind of a CPU device is named "cpu".
TEST(DeviceKindNameTest, NamesTheCpuKind) {
  EXPECT_EQ(DeviceKindName(DeviceKind::kCpu), "cpu");
}

// The kind of a GPU device is named "gpu".
TEST(DeviceKindNameTest, NamesTheGpuKind) {
  EXPECT_EQ(DeviceKindName(DeviceKind::kGpu), "gpu");
}

// A CPU device is named by its NUMA node: node 1 is "cpu1".
TEST(DeviceNameTest, NamesACpuDeviceByItsNumaNode) {
  EXPECT_EQ(DeviceName(base::identity::NumaNode{1}), "cpu1");
}

// A GPU device is named by its ordinal: ordinal 0 is "gpu0".
TEST(DeviceNameTest, NamesAGpuDeviceByItsOrdinal) {
  EXPECT_EQ(DeviceName(base::identity::CudaOrdinal{0}), "gpu0");
}

}  // namespace
}  // namespace umbra::contract::metric
