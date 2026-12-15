// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a light is flattened into a LightRecord: the parameters every light
// has, then those its shape gives, by visiting the variant. See
// light_record.h for the record.

#include "light_record.h"

#include <array>
#include <cstdint>
#include <numbers>
#include <optional>
#include <utility>
#include <variant>

#include "rows.h"
#include "umbra/core/safety.h"
#include "umbra/device/render_data.h"

namespace umbra::device::gpu::backend {

namespace {

// The id of `texture`, or kNoTexture when there is none.
std::uint32_t TextureOf(const std::optional<device::TextureId>& texture) {
  return texture.has_value() ? std::to_underlying(*texture) : kNoTexture;
}

// The angle of `degrees` degrees, in radians, rounded to float: a half turn,
// 180 degrees, is π radians.
float RadiansOf(double degrees) {
  return static_cast<float>(degrees * std::numbers::pi / 180.0);
}

// Fills the record of a light with what its shape gives: its sizes, in
// meters, a distant light's angular diameter, in radians, and the texture,
// format and orientation of a rect or a dome.
class ShapeVisitor {
 public:
  explicit ShapeVisitor(LightRecord& record UMBRA_LIFETIMEBOUND)
      : record_(&record) {}

  void operator()(const device::Light::Sphere& sphere) const {
    Size(sphere.radius, 0.0);
  }
  void operator()(const device::Light::Rect& rect) const {
    Size(rect.width, rect.height);
    record_->texture = TextureOf(rect.texture);
  }
  void operator()(const device::Light::Disk& disk) const {
    Size(disk.radius, 0.0);
  }
  void operator()(const device::Light::Cylinder& cylinder) const {
    Size(cylinder.length, cylinder.radius);
  }
  void operator()(const device::Light::Distant& distant) const {
    record_->angular_diameter = RadiansOf(distant.angle);
  }
  void operator()(const device::Light::Dome& dome) const {
    record_->texture = TextureOf(dome.texture);
    record_->dome_format = dome.format;
    record_->orientation = RowsOf(dome.orientation);
  }
  void operator()(const device::Light::Portal& portal) const {
    Size(portal.width, portal.height);
  }

 private:
  // Sets the record's two sizes, in meters, rounded to float.
  void Size(double first, double second) const {
    record_->size = {static_cast<float>(first), static_cast<float>(second)};
  }

  // The record it fills, which outlives it.
  LightRecord* record_;
};

}  // namespace

LightRecord RecordOf(const device::Light& light) {
  LightRecord record{};
  record.shape = static_cast<std::uint32_t>(light.shape.index());
  record.normalization = light.normalization;
  record.intensity = light.intensity;
  record.exposure = light.exposure;
  record.color = light.color.rgb;
  record.color_temperature = light.color_temperature.value_or(0.0F);
  record.cone_angle = light.cone_angle;
  record.instance_count = static_cast<std::uint32_t>(light.instances.size());
  std::visit(ShapeVisitor(record), light.shape);
  return record;
}

}  // namespace umbra::device::gpu::backend
