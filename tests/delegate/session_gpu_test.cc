// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that a render end to end (include/umbra/delegate/session.h) gives
// the same image on the GPU as on the CPU: the example Cornell box,
// examples/cornell_box.usda, synced through Hydra into each device and
// rendered by the placeholder integrator, unlit, as the base color of its
// first hits (include/umbra/integrator/placeholder.h).
//
// The two renders share all but each device's own part: the same stage,
// the same sync, the same single-source integrator and sampler, so the
// same camera ray for each sample. So their films agree within the
// integrator's test of two devices' films
// (tests/integrator/device_agreement.h), whose reasons hold here as for the
// device's own comparison (tests/device/gpu/module_test.cc); this one adds what
// a stage brings, the materials, lights and camera as the render delegate syncs
// them, which a change set made by hand leaves out.
//
// The stage renders smaller and with fewer samples than the example does,
// 128 × 128 pixels at 4 samples each, to keep within the tests' time limit
// on the CPU; the scene, and so what the devices are compared on, is the
// example's.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>

#include "device_agreement.h"
#include "stage_render.h"
#include "umbra/device/device.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"

namespace umbra::delegate {
namespace {

// The resolution and the samples per pixel of the example, and those the
// test renders.
constexpr std::string_view kExampleResolution = "int2 resolution = (512, 512)";
constexpr std::string_view kTestResolution = "int2 resolution = (128, 128)";
constexpr std::string_view kExampleSamples = "int umbra:samplesPerPixel = 256";
constexpr std::string_view kTestSamples = "int umbra:samplesPerPixel = 4";
// The pixels of the test's render.
constexpr std::size_t kPixels = 128 * 128;

// How closely the films must agree: float32 rounding, but for the pixels
// some of whose samples graze an edge, half a percent of them, as the
// device's own comparison allows.
constexpr integrator::testing::Agreement kAgreement{
    .tolerance = 1e-3F,
    .most_mismatches = kPixels / 200,
};

// The text of `path`, or an empty string when it cannot be read.
std::string ReadText(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

// `text` with its first `from` replaced by `to`, or empty when it holds no
// `from`.
std::string Replaced(std::string text, std::string_view from,
                     std::string_view to) {
  const std::size_t at = text.find(from);
  if (at == std::string::npos) {
    return {};
  }
  return text.replace(at, from.size(), to);
}

// The example Cornell box, at the test's resolution and samples per pixel,
// or empty when the example no longer says what the test replaces.
std::string CornellBox() {
  const std::string example =
      ReadText(std::filesystem::path(UMBRA_EXAMPLES_DIR) / "cornell_box.usda");
  return Replaced(Replaced(example, kExampleResolution, kTestResolution),
                  kExampleSamples, kTestSamples);
}

// The GPU renders the example's unlit base color, and its depth, as the CPU
// does, within kAgreement.
TEST(SessionGpuTest, RendersTheCornellBoxAsTheCpuDoes) {
  const std::string usda = CornellBox();
  ASSERT_FALSE(usda.empty())
      << "examples/cornell_box.usda no longer sets the resolution and the "
         "samples per pixel this test replaces";
  const auto initialized = StageRender::Initialize();
  ASSERT_TRUE(initialized.has_value()) << initialized.error().message();
  auto module = device::gpu::Module::Load(UMBRA_GPU_MODULE_PATH);
  ASSERT_TRUE(module.has_value()) << module.error().message();
  const auto gpus = module->DescribeDevices();
  if (!gpus.has_value() || gpus->gpus.empty() ||
      gpus->gpus.front().usability != device::gpu::GpuUsability::kUsable) {
    GTEST_SKIP() << "no usable GPU";
  }
  auto gpu = module->CreateDevice(gpus->gpus.front().ordinal);
  ASSERT_TRUE(gpu.has_value()) << gpu.error().message();
  const std::array<device::Device*, 1> gpu_devices = {gpu->get()};

  auto on_cpu = StageRender::Open(usda);
  ASSERT_TRUE(on_cpu.has_value()) << on_cpu.error().message();
  auto on_gpu = StageRender::Open(usda, gpu_devices);
  ASSERT_TRUE(on_gpu.has_value()) << on_gpu.error().message();
  const auto cpu_frame = (*on_cpu)->RenderFrame();
  ASSERT_TRUE(cpu_frame.has_value()) << cpu_frame.error().message();
  const auto gpu_frame = (*on_gpu)->RenderFrame();
  ASSERT_TRUE(gpu_frame.has_value()) << gpu_frame.error().message();

  for (const std::string_view var : {"color", "depth"}) {
    const std::span<const float> expected = (*on_cpu)->Pixels(var);
    const std::span<const float> actual = (*on_gpu)->Pixels(var);
    ASSERT_FALSE(expected.empty()) << var;
    EXPECT_TRUE(integrator::testing::FilmsAgree(
        expected, actual, expected.size() / kPixels, kAgreement))
        << var;
  }
}

}  // namespace
}  // namespace umbra::delegate
