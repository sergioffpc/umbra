// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests that a render end to end
// (include/umbra/render/frontend/session/session.h) gives the same image on
// the GPU as on the CPU. The devices of a render share the samples of one
// image. If a GPU saw another scene than the CPU does, that image would be a
// mix of the two.
//
// The test syncs the example Cornell box, examples/cornell_box.usda, through
// Hydra into each device. It compares what the camera's rays meet first: the
// albedo, the share of light that the surface sends back, the normal, the
// direction that the surface faces, and the depth. It also compares the color,
// the light that the paths carry
// (include/umbra/render/backend/integrator/indirect_light.h).
//
// Why they agree. The two renders share all but each device's own part: the
// same stage, the same sync, the same single-source camera rays and sampler.
// tests/render/backend/integrator/device_agreement.h says why the films then
// agree but for rounding and a few pixels at edges, and how it compares them.
//
// What this test adds. tests/device/gpu/module_test.cc compares the devices
// too, on a change set made by hand. Here the materials, lights and camera come
// from a stage, as the render delegate syncs them.
//
// A layer of the test's own renders the example smaller and with fewer
// samples than the example's settings: 128 × 128 pixels at 4 samples each.
// That keeps the test within the tests' time limit on the CPU. The scene,
// and so what the devices are compared on, is the example's.

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>

#include "device_agreement.h"
#include "stage_render.h"
#include "umbra/device/gpu/module.h"
#include "umbra/device/gpu/module_abi.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::render::frontend::session {
namespace {

// The pixels of the test's render.
constexpr std::size_t kPixels = 128 * 128;

// How closely the device films must agree: within rounding, except at the
// edge pixels.
constexpr backend::integrator::testing::Agreement kAgreement =
    backend::integrator::testing::EdgeAgreement(kPixels);

// How closely the light of the device films must agree: to rounding in most
// pixels, and within noise over the image.
const backend::integrator::testing::LightAgreement kLightAgreement =
    backend::integrator::testing::PathAgreement(kPixels);

// A layer over the example Cornell box, built as the reference scene
// tests/references/cornell_box.usda is. The example's stage is its
// sublayer, by absolute path, since the layer is written elsewhere. Render
// settings of its own render it at the test's resolution and samples, into
// its color, albedo, normal and depth.
std::string CornellBox() {
  const std::filesystem::path example =
      std::filesystem::path(UMBRA_EXAMPLES_DIR) / "cornell_box.usda";
  return std::format(R"(#usda 1.0
(
    subLayers = [@{}@]
    defaultPrim = "World"
    metersPerUnit = 0.001
    upAxis = "Y"
    renderSettingsPrimPath = "/Render/devices"
)

over Scope "Render"
{{
    def RenderSettings "devices"
    {{
        rel camera = </World/camera>
        int2 resolution = (128, 128)
        int umbra:samplesPerPixel = 4
        rel products = </Render/devices_product>
    }}

    def RenderProduct "devices_product"
    {{
        token productName = "cornell_box.exr"
        rel orderedVars = [</Render/color>, </Render/albedo>,
                           </Render/normal>, </Render/depth>]
    }}

    def RenderVar "color"
    {{
        uniform string sourceName = "color"
    }}

    def RenderVar "albedo"
    {{
        uniform string sourceName = "albedo"
    }}

    def RenderVar "normal"
    {{
        uniform string sourceName = "normal"
    }}

    def RenderVar "depth"
    {{
        uniform string sourceName = "depth"
    }}
}}
)",
                     example.string());
}

// The GPU and the CPU meet the same surfaces, and carry the same light. The
// case: the GPU finds the example's albedo, normals and depth as the CPU
// does, within kAgreement, and its color within kLightAgreement.
TEST(SessionGpuTest, RendersTheCornellBoxAsTheCpuDoes) {
  const std::string usda = CornellBox();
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
  const std::array<device::pipeline::Device*, 1> gpu_devices = {gpu->get()};

  auto on_cpu = StageRender::Open(usda);
  ASSERT_TRUE(on_cpu.has_value()) << on_cpu.error().message();
  auto on_gpu = StageRender::Open(usda, gpu_devices);
  ASSERT_TRUE(on_gpu.has_value()) << on_gpu.error().message();
  const auto cpu_frame = (*on_cpu)->RenderFrame();
  ASSERT_TRUE(cpu_frame.has_value()) << cpu_frame.error().message();
  const auto gpu_frame = (*on_gpu)->RenderFrame();
  ASSERT_TRUE(gpu_frame.has_value()) << gpu_frame.error().message();

  for (const std::string_view var : {"albedo", "normal", "depth"}) {
    const std::span<const float> expected = (*on_cpu)->Pixels(var);
    const std::span<const float> actual = (*on_gpu)->Pixels(var);
    ASSERT_FALSE(expected.empty()) << var;
    EXPECT_TRUE(backend::integrator::testing::FilmsAgree(
        expected, actual, expected.size() / kPixels, kAgreement))
        << var;
  }
  const std::span<const float> expected = (*on_cpu)->Pixels("color");
  ASSERT_FALSE(expected.empty());
  EXPECT_TRUE(backend::integrator::testing::LightAgrees(
      expected, (*on_gpu)->Pixels("color"), expected.size() / kPixels,
      kLightAgreement));
}

}  // namespace
}  // namespace umbra::render::frontend::session
