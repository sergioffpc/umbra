// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a frame's report writes what one device rendered
// (src/coordinator/run/device_report.h). The report is JSON, for programs to
// read. Each test builds a device's figures by hand, as a render node sends
// them, and compares the JSON text. The tests check two things:
//
// - The entry of a product holds the device's figures of that product,
//   unchanged.
// - The entry of the device sums the rays and the dropped samples over its
//   products.

#include "device_report.h"

#include <gtest/gtest.h>

#include <string>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/network/protocol/render_node_figures.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::contract::pass::RayCount;
using ::umbra::network::protocol::DeviceFigures;
using ::umbra::network::protocol::DeviceProductFigures;

// The JSON text of `value`.
std::string TextOf(const base::bridge::json::Value& value) {
  const auto text = base::bridge::json::Serialize(value);
  EXPECT_TRUE(text.has_value());
  return text.value_or("");
}

// The figures of a device on one product. It rendered 8 passes in 2 batches of
// 1.5 s on average, over 4 s, of which it waited 1 s. It traced `camera`,
// `bounce` and `shadow` rays, and dropped `dropped` samples.
DeviceProductFigures ProductOf(std::uint64_t camera, std::uint64_t bounce,
                               std::uint64_t shadow, std::uint64_t dropped) {
  return {
      .passes = base::quantity::PassCount(8),
      .batches = base::quantity::BatchCount(2),
      .batch_time = contract::metric::PhaseTime(1.5),
      .time = contract::metric::PhaseTime(4.0),
      .waiting = contract::metric::PhaseTime(1.0),
      .dropped_samples = base::quantity::SampleTotal(dropped),
      .rays = {.camera = RayCount(camera),
               .bounce = RayCount(bounce),
               .shadow = RayCount(shadow)},
  };
}

// A product's entry holds its figures as the render node sent them, and its
// rays by kind: camera, bounce and shadow.
TEST(DeviceReportTest, AProductHoldsItsFiguresAndItsRays) {
  EXPECT_EQ(TextOf(DeviceProductOf(ProductOf(100, 250, 400, 0))),
            R"({"passes":8,"batches":2,"batch_seconds":1.5,"seconds":4.0,)"
            R"("waiting_seconds":1.0,)"
            R"("rays":{"camera":100,"bounce":250,"shadow":400}})");
}

// A device that rendered no batch of a product has no mean batch time. The
// entry says null, and not 0, which would read as a very fast batch.
TEST(DeviceReportTest, AProductOfNoBatchHasNoBatchTime) {
  DeviceProductFigures product = ProductOf(0, 0, 0, 0);
  product.batches = base::quantity::BatchCount();
  EXPECT_NE(TextOf(DeviceProductOf(product)).find(R"("batch_seconds":null)"),
            std::string::npos);
}

// A device's rays and dropped samples are the sums over its products.
TEST(DeviceReportTest, ADeviceSumsItsProductsRaysAndDroppedSamples) {
  const DeviceFigures device{
      .name = "cpu0",
      .fit = contract::metric::CommitFit::kFits,
      .commit = {},
      .products = {ProductOf(100, 250, 400, 3), ProductOf(1, 2, 3, 4)},
      .waiting = {},
  };
  EXPECT_EQ(TextOf(DeviceRaysOf(device)),
            R"({"camera":101,"bounce":252,"shadow":403})");
  EXPECT_EQ(DroppedBy(device), base::quantity::SampleTotal(7));
}

// A device that sat the frame out rendered no product. So its rays are null,
// and it dropped no sample.
TEST(DeviceReportTest, ADeviceThatSatOutHasNoRays) {
  const DeviceFigures device{
      .name = "cpu1",
      .fit = contract::metric::CommitFit::kSatOut,
      .commit = {},
      .products = {},
      .waiting = {},
  };
  EXPECT_EQ(TextOf(DeviceRaysOf(device)), "null");
  EXPECT_EQ(DroppedBy(device), base::quantity::SampleTotal());
}

}  // namespace
}  // namespace umbra::coordinator::run
