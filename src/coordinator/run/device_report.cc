// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the entry of a device in the report is written. See
// src/coordinator/run/device_report.h. Each figure is written as the render
// node sent it. A mean time over no batch is null. The samples dropped and the
// rays are added up over the products of the device.

#include "device_report.h"

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/metric/report_json.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/network/protocol/render_node_figures.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::base::bridge::json::Object;
using ::umbra::base::bridge::json::Value;
using ::umbra::contract::metric::SecondsOf;

// The rays of `rays`, by kind.
Value RaysOf(const contract::pass::RayCounts& rays) {
  return Object{
      {.name = "camera", .value = rays.camera.Value()},
      {.name = "bounce", .value = rays.bounce.Value()},
      {.name = "shadow", .value = rays.shadow.Value()},
  };
}

}  // namespace

Value DeviceRaysOf(const network::protocol::DeviceFigures& device) {
  if (device.products.empty()) {
    return {};
  }
  contract::pass::RayCounts rays;
  for (const network::protocol::DeviceProductFigures& product :
       device.products) {
    rays += product.rays;
  }
  return RaysOf(rays);
}

Value DeviceProductOf(const network::protocol::DeviceProductFigures& product) {
  return Object{
      {.name = "passes", .value = product.passes.Value()},
      {.name = "batches", .value = product.batches},
      {
          .name = "batch_seconds",
          .value = product.batches > base::quantity::BatchCount()
                       ? Value(SecondsOf(product.batch_time))
                       : Value(),
      },
      {.name = "seconds", .value = SecondsOf(product.time)},
      {.name = "waiting_seconds", .value = SecondsOf(product.waiting)},
      {.name = "rays", .value = RaysOf(product.rays)},
  };
}

base::quantity::SampleTotal DroppedBy(
    const network::protocol::DeviceFigures& device) {
  base::quantity::SampleTotal dropped;
  for (const network::protocol::DeviceProductFigures& product :
       device.products) {
    dropped += product.dropped_samples;
  }
  return dropped;
}

}  // namespace umbra::coordinator::run
