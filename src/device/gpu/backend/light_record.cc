// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a light is flattened into a LightRecord. The record first takes the
// parameters that every light has. A visit of the variant then adds what the
// shape gives. See light_record.h for the record.

#include "light_record.h"

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>

#include "rows.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::gpu::backend {

namespace {

// The id of `texture`, or kNoTexture when there is none.
std::uint32_t TextureOf(
    const std::optional<contract::prim::TextureId>& texture) {
  return texture.has_value() ? std::to_underlying(*texture) : kNoTexture;
}

// Fills the record of a light with what its shape gives. That is the
// sizes, a distant light's angular diameter, and the texture of a rect or
// a dome. A dome also gives its format and orientation.
class ShapeVisitor {
 public:
  explicit ShapeVisitor(LightRecord& record UMBRA_LIFETIMEBOUND)
      : record_(&record) {}

  void operator()(const contract::prim::Light::Sphere& sphere) const {
    Size(sphere.radius, {});
  }
  void operator()(const contract::prim::Light::Rect& rect) const {
    Size(rect.width, rect.height);
    record_->texture = TextureOf(rect.texture);
  }
  void operator()(const contract::prim::Light::Disk& disk) const {
    Size(disk.radius, {});
  }
  void operator()(const contract::prim::Light::Cylinder& cylinder) const {
    Size(cylinder.length, cylinder.radius);
  }
  void operator()(const contract::prim::Light::Distant& distant) const {
    record_->angular_diameter =
        base::quantity::Radians<float>(distant.angular_diameter);
  }
  void operator()(const contract::prim::Light::Dome& dome) const {
    record_->texture = TextureOf(dome.texture);
    record_->dome_format = dome.format;
    record_->orientation = RowsOf(dome.orientation);
  }
  void operator()(const contract::prim::Light::Portal& portal) const {
    Size(portal.width, portal.height);
  }

 private:
  // Sets the record's two sizes, rounded to float.
  void Size(base::quantity::Meters<double> first,
            base::quantity::Meters<double> second) const {
    record_->size = {
        base::quantity::Meters<float>(first),
        base::quantity::Meters<float>(second),
    };
  }

  // The record that the visitor fills. The record outlives the visitor.
  LightRecord* record_;
};

}  // namespace

LightRecord RecordOf(const contract::prim::Light& light) {
  LightRecord record{};
  record.shape = static_cast<std::uint32_t>(light.shape.index());
  record.normalization = light.normalization;
  record.intensity = light.intensity;
  record.exposure = light.exposure;
  record.color = light.color;
  if (light.color_temperature.has_value()) {
    record.tint = Tint::kBlackbody;
    record.color_temperature = *light.color_temperature;
  }
  record.cone_angle = light.cone_angle;
  record.instance_count = static_cast<std::uint32_t>(light.instances.size());
  std::visit(ShapeVisitor(record), light.shape);
  return record;
}

}  // namespace umbra::device::gpu::backend
