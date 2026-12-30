// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the choice of a render's devices
// (include/umbra/device/pipeline/device_choice.h): how a value of --devices is
// read, and how its devices are found on a machine. The module is right when:
// - a value says one kind: all or none with a kind, or names of one kind;
// - any other value is refused, with a message that says what to write
//   instead;
// - the devices of a machine are its CPU nodes, then its usable GPUs, each
//   under its name;
// - a choice gives every device of its kind, those that it names in its
//   order, or none;
// - a name that the machine lacks is refused, and so is every GPU on a machine
//   without a usable one. A render on GPUs never falls back to the CPUs.

#include "umbra/device/pipeline/device_choice.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/contract/metric/device_kind.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::identity::CudaOrdinal;
using ::umbra::base::identity::NumaNode;
using ::umbra::contract::metric::DeviceKind;

// A machine that offers two CPU nodes, and the GPUs 0 and 3. It offers no
// GPU 1 or 2: a machine offers only the GPUs that umbra can use.
MachineDevices TwoNodesTwoGpus() {
  return {
      .cpus = {NumaNode(0), NumaNode(1)},
      .gpus = {CudaOrdinal(0), CudaOrdinal(3)},
      .no_gpu_reason = {},
  };
}

// A machine with one CPU node and no GPU.
MachineDevices OneNodeNoGpu() {
  return {
      .cpus = {NumaNode(0)},
      .gpus = {},
      .no_gpu_reason = "the machine has none",
  };
}

// The names of `devices`, in their order.
std::vector<std::string> NamesOf(const std::vector<RenderDevice>& devices) {
  std::vector<std::string> names;
  for (const RenderDevice& device : devices) {
    names.push_back(device.name);
  }
  return names;
}

// The message of the error with which ParseDevices refuses `spec`. Fails the
// test when the value is read, or when the error is not a usage error.
std::string RefusalOf(std::string_view spec) {
  const auto choice = ParseDevices(spec);
  EXPECT_FALSE(choice.has_value()) << spec;
  if (choice.has_value()) {
    return {};
  }
  EXPECT_EQ(choice.error().code(), ErrorCode::kInvalidArgument) << spec;
  return std::string(choice.error().message());
}

// The option not given renders on every CPU node.
TEST(DeviceChoiceTest, NoValueIsEveryCpu) {
  const auto choice = ParseDevices("");

  ASSERT_TRUE(choice.has_value()) << choice.error().message();
  EXPECT_EQ(choice->kind, DeviceKind::kCpu);
  EXPECT_EQ(choice->pick, DevicePick::kAll);
  EXPECT_TRUE(choice->names.empty());
}

// all and none each take one kind after them.
TEST(DeviceChoiceTest, AllAndNoneTakeAKind) {
  const auto every_gpu = ParseDevices("all,gpu");
  const auto no_cpu = ParseDevices("none,cpu");

  ASSERT_TRUE(every_gpu.has_value()) << every_gpu.error().message();
  EXPECT_EQ(every_gpu->kind, DeviceKind::kGpu);
  EXPECT_EQ(every_gpu->pick, DevicePick::kAll);
  ASSERT_TRUE(no_cpu.has_value()) << no_cpu.error().message();
  EXPECT_EQ(no_cpu->kind, DeviceKind::kCpu);
  EXPECT_EQ(no_cpu->pick, DevicePick::kNone);
}

// Names alone say their kind by their first letters, and keep their order.
TEST(DeviceChoiceTest, NamesSayTheirKindAndKeepTheirOrder) {
  const auto gpus = ParseDevices("gpu3,gpu0");
  const auto cpu = ParseDevices("cpu1");

  ASSERT_TRUE(gpus.has_value()) << gpus.error().message();
  EXPECT_EQ(gpus->kind, DeviceKind::kGpu);
  EXPECT_EQ(gpus->pick, DevicePick::kNamed);
  EXPECT_EQ(gpus->names, (std::vector<std::string>{"gpu3", "gpu0"}));
  ASSERT_TRUE(cpu.has_value()) << cpu.error().message();
  EXPECT_EQ(cpu->kind, DeviceKind::kCpu);
  EXPECT_EQ(cpu->names, (std::vector<std::string>{"cpu1"}));
}

// all, none and a kind each need the other half, and the error writes the
// value that the user meant.
TEST(DeviceChoiceTest, RefusesHalfAValue) {
  EXPECT_EQ(RefusalOf("all"),
            "--devices=all needs a kind of device: write --devices=all,cpu or "
            "--devices=all,gpu");
  EXPECT_EQ(RefusalOf("none"),
            "--devices=none needs a kind of device: write --devices=none,cpu "
            "or --devices=none,gpu");
  EXPECT_EQ(RefusalOf("gpu"),
            "--devices=gpu names no device: write --devices=all,gpu for every "
            "one, or a name, as in --devices=gpu0");
}

// all, none and a kind stand with one kind, and with nothing else: not with a
// name, a second kind, or in another order.
TEST(DeviceChoiceTest, RefusesAPickBesideAnythingButOneKind) {
  for (const std::string_view spec :
       {"all,gpu0", "all,cpu,gpu", "gpu,all", "cpu,gpu", "all,none", "gpu0,gpu",
        "all,"}) {
    EXPECT_EQ(RefusalOf(spec), std::string("--devices=") + std::string(spec) +
                                   ": write all or none with one kind, as in "
                                   "--devices=all,gpu, or names alone, as in "
                                   "--devices=gpu0,gpu1")
        << spec;
  }
}

// A run renders on one kind of device. The error splits the names by kind, so
// that the user copies one half.
TEST(DeviceChoiceTest, RefusesNamesOfBothKinds) {
  EXPECT_EQ(RefusalOf("cpu0,gpu1,cpu1"),
            "--devices=cpu0,gpu1,cpu1: a run renders on CPU devices or on GPU "
            "devices, never on both: write --devices=cpu0,cpu1 or "
            "--devices=gpu1");
}

// A name is a kind and a number, given once.
TEST(DeviceChoiceTest, RefusesAMalformedName) {
  EXPECT_EQ(RefusalOf("gpu0,"), "--devices=gpu0,: a device name is empty");
  EXPECT_EQ(RefusalOf("gpu0,gpu0"), "device 'gpu0' is given twice");
  for (const std::string_view name : {"tpu0", "gpux", "0", "gpu-1", "GPU0"}) {
    EXPECT_EQ(RefusalOf(name), std::string("unknown device '") +
                                   std::string(name) +
                                   "'; run umbra devices to list them")
        << name;
  }
}

// A machine offers its CPU nodes first, then its usable GPUs, each under the
// name that says its kind and its number.
TEST(DeviceChoiceTest, AMachineOffersItsCpuNodesThenItsGpus) {
  const std::vector<RenderDevice> devices = RenderDevices(TwoNodesTwoGpus());

  EXPECT_EQ(NamesOf(devices),
            (std::vector<std::string>{"cpu0", "cpu1", "gpu0", "gpu3"}));
  EXPECT_EQ(devices.front().kind(), DeviceKind::kCpu);
  EXPECT_EQ(std::get<NumaNode>(devices.at(1).id), NumaNode(1));
  EXPECT_EQ(devices.back().kind(), DeviceKind::kGpu);
  EXPECT_EQ(std::get<CudaOrdinal>(devices.back().id), CudaOrdinal(3));
}

// all gives every device of the kind, and no device of the other.
TEST(DeviceChoiceTest, AllGivesEveryDeviceOfTheKind) {
  const auto cpus = ResolveDevices(
      {.kind = DeviceKind::kCpu, .pick = DevicePick::kAll, .names = {}},
      TwoNodesTwoGpus());
  const auto gpus = ResolveDevices(
      {.kind = DeviceKind::kGpu, .pick = DevicePick::kAll, .names = {}},
      TwoNodesTwoGpus());

  ASSERT_TRUE(cpus.has_value()) << cpus.error().message();
  EXPECT_EQ(NamesOf(*cpus), (std::vector<std::string>{"cpu0", "cpu1"}));
  ASSERT_TRUE(gpus.has_value()) << gpus.error().message();
  EXPECT_EQ(NamesOf(*gpus), (std::vector<std::string>{"gpu0", "gpu3"}));
}

// Named devices come in the order of the value, not of the machine.
TEST(DeviceChoiceTest, NamedDevicesComeInTheOrderGiven) {
  const auto chosen = ResolveDevices({.kind = DeviceKind::kGpu,
                                      .pick = DevicePick::kNamed,
                                      .names = {"gpu3", "gpu0"}},
                                     TwoNodesTwoGpus());

  ASSERT_TRUE(chosen.has_value()) << chosen.error().message();
  EXPECT_EQ(NamesOf(*chosen), (std::vector<std::string>{"gpu3", "gpu0"}));
}

// none gives no device, also of a kind that the machine lacks: such a render
// forks no render node of its own.
TEST(DeviceChoiceTest, NoneGivesNoDevice) {
  const auto chosen = ResolveDevices(
      {.kind = DeviceKind::kGpu, .pick = DevicePick::kNone, .names = {}},
      OneNodeNoGpu());

  ASSERT_TRUE(chosen.has_value()) << chosen.error().message();
  EXPECT_TRUE(chosen->empty());
}

// A name that is well formed, and of no device that the machine offers, is
// refused.
TEST(DeviceChoiceTest, RefusesANameThatTheMachineLacks) {
  const auto chosen = ResolveDevices({.kind = DeviceKind::kGpu,
                                      .pick = DevicePick::kNamed,
                                      .names = {"gpu0", "gpu1"}},
                                     TwoNodesTwoGpus());

  ASSERT_FALSE(chosen.has_value());
  EXPECT_EQ(chosen.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(chosen.error().message(),
            "unknown device 'gpu1'; run umbra devices to list them");
}

// Every GPU of a machine without a usable one is refused, with the machine's
// reason. The render does not fall back to the CPUs.
TEST(DeviceChoiceTest, RefusesEveryGpuWhenNoneIsUsable) {
  const auto chosen = ResolveDevices(
      {.kind = DeviceKind::kGpu, .pick = DevicePick::kAll, .names = {}},
      OneNodeNoGpu());

  ASSERT_FALSE(chosen.has_value());
  EXPECT_EQ(chosen.error().code(), ErrorCode::kInvalidArgument);
  EXPECT_EQ(chosen.error().message(),
            "--devices=all,gpu: no usable GPU: the machine has none; run umbra "
            "devices to list the devices");
}

}  // namespace
}  // namespace umbra::device::pipeline
