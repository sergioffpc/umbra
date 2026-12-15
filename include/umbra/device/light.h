// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A light: an emitter of one of six shapes, or a portal, placed by its
// instances.
//
// Read in the units and conventions of render data: see
// include/umbra/device/render_data.h.

#pragma once

#include <array>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>

#include "umbra/core/quantity.h"
#include "umbra/core/safety.h"
#include "umbra/device/color.h"
#include "umbra/device/emission.h"
#include "umbra/device/instance.h"
#include "umbra/device/prim_id.h"
#include "umbra/math/spaces.h"
#include "umbra/math/transform.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device {

// How the texture of a dome light maps onto the directions around it.
enum class DomeTextureFormat : std::uint8_t {
  // As the file tells, latlong when it tells nothing.
  kAutomatic,
  // Longitude across, latitude down, as OpenEXR defines it.
  kLatlong,
  // An image of the environment reflected in a sphere, seen orthographically.
  kMirroredBall,
  // As kMirroredBall, with the radius proportional to the angle.
  kAngular,
  // The six faces of a cube, as a vertical cross.
  kCubeMapVerticalCross,
};

// An IES profile (IESNA LM-63), in type C photometry, symmetries unfolded:
// the luminous intensity a light emits in each direction, sampled over a
// grid of vertical and horizontal angles, as the file measures it.
struct IesProfile {
  // The vertical angles, ascending, within 0 and π: 0 is the profile's
  // nadir.
  std::span<const core::Radians<float>> vertical_angles;
  // The horizontal angles, ascending, within 0 and 2π.
  std::span<const core::Radians<float>> horizontal_angles;
  // The intensity, in candelas, at each angle: as many as vertical angles
  // for each horizontal angle, one horizontal angle after another.
  std::span<const float> candelas;
  // Its power: its mean intensity, in candelas, over the sphere, or over the
  // hemisphere when its vertical angles span about 90 degrees or less.
  float power = 0.0F;
  // kNormalized: what it gives is divided by its power, so that it shapes
  // the light's emission and keeps its power (shaping:ies:normalize). The
  // candelas are held as measured either way.
  Normalization normalization = Normalization::kUnnormalized;
};

// The members of an IES profile, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const IesProfile& profile) {
  const auto& [vertical_angles, horizontal_angles, candelas, power,
               normalization] = profile;
  return std::tie(vertical_angles, horizontal_angles, candelas, power,
                  normalization);
}

// A light, an emitter of one of six shapes or a portal, placed by its
// instances. Every light lights every instance and is seen by camera rays:
// light and shadow linking are decided
// (docs/adr/0041-lights-link-and-prims-choose-their-rays.md) and not built, so
// the render delegate warns of them and ignores them. It has no artistic
// control without a physical counterpart
// (docs/adr/0010-lights-are-physical.md). A portal keeps the default emission.
struct Light {
  // A sphere, around its origin, that emits outwards from its whole
  // surface (see include/umbra/light/light_shapes.h for how rays meet the
  // shapes).
  struct Sphere {
    // From its center to its surface.
    core::Meters<double> radius{0.0};
  };
  // A rectangle in its XY plane, centered on its origin, that emits toward
  // its -Z axis, with the texture that colors it, if any.
  struct Rect {
    // Along X.
    core::Meters<double> width{0.0};
    // Along Y.
    core::Meters<double> height{0.0};
    // The texture across it, which multiplies its color; none for a
    // uniform color.
    std::optional<TextureId> texture;
  };
  // A disk in its XY plane, centered on its origin, that emits toward its
  // -Z axis.
  struct Disk {
    // From its center to its rim.
    core::Meters<double> radius{0.0};
  };
  // A cylinder along its X axis, centered on its origin, without caps, that
  // emits outwards from its side.
  struct Cylinder {
    // Along X, from one end to the other.
    core::Meters<double> length{0.0};
    // From its axis to its side.
    core::Meters<double> radius{0.0};
  };
  // A light infinitely far away, toward its +Z axis, that shines toward
  // -Z, such as the sun.
  struct Distant {
    // The diameter of the disk it subtends: 0.53° for the sun seen from the
    // Earth; 0 for parallel light, which casts hard shadows.
    core::Radians<double> angular_diameter{0.0};
  };
  // The environment, infinitely far away, colored by its texture if any.
  struct Dome {
    // The image of the environment; none for a uniform color.
    std::optional<TextureId> texture;
    // How the texture maps onto the directions around the dome.
    DomeTextureFormat format = DomeTextureFormat::kAutomatic;
    // The rotation from the dome's own frame, where its top pole is +Y and
    // its texture maps as its format says, to the light's space: the
    // alignment of its pole with the stage's up axis, when the stage asks
    // for it.
    math::Transformd<math::Dome, math::Light> orientation;
    // The portals that guide its sampling: lights the device holds, whose
    // shape is a Portal.
    std::span<const LightId> portals;
  };
  // An opening, such as a window, through which the domes whose portals
  // hold it shine: a rectangle in its XY plane, centered on its origin,
  // that transmits toward its -Z axis. It only guides their sampling, and
  // emits nothing.
  struct Portal {
    // Along X.
    core::Meters<double> width{0.0};
    // Along Y.
    core::Meters<double> height{0.0};
  };
  // Its shape and the sizes of that shape, in the light's own space.
  using Shape =
      std::variant<Sphere, Rect, Disk, Cylinder, Distant, Dome, Portal>;

  // Its id among the lights.
  LightId id{};
  // The path of its prim ("/World/key").
  std::string_view path;
  // Its shape.
  Shape shape;
  // Its luminance, in nits (cd/m²), before its color: L = intensity ·
  // 2ᴱ, E the exposure below (see src/delegate/light.h).
  float intensity = 1.0F;
  // The power of 2 that scales intensity, in stops: +1 doubles the light.
  float exposure = 0.0F;
  // Whether the emission is divided by the light's world-space area, or by
  // the solid angle of a distant light.
  Normalization normalization = Normalization::kUnnormalized;
  // The color it emits, of the illuminant kind
  // (docs/adr/0007-spectral-rendering-from-acescg.md).
  Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The temperature, in kelvin, of the blackbody whose spectrum, normalized
  // so that 6500 K is white, multiplies its color; none for its color alone.
  // It is never turned into RGB.
  std::optional<float> color_temperature;
  // The half-angle of the cone around its -Z axis outside which it emits
  // nothing, from 0 to π; π for no cone.
  core::Radians<float> cone_angle{std::numbers::pi_v<float>};
  // The IES profile that shapes its emission, if any.
  std::optional<IesProfile> ies_profile;
  // Its placements, without primvars: at least one.
  std::span<const LightInstance> instances;
  // The tilt factor of each instance, in the order of `instances`: how its
  // IES profile's TILT data scales its emission at the inclination it is
  // mounted at, applied whether or not the profile is normalized. 1 when it
  // has no IES profile, or the profile has no TILT data.
  std::span<const float> tilt_factors;
};

// The members of a sphere light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Sphere& sphere) {
  const auto& [radius] = sphere;
  return std::tie(radius);
}

// The members of a rect light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Rect& rect) {
  const auto& [width, height, texture] = rect;
  return std::tie(width, height, texture);
}

// The members of a disk light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Disk& disk) {
  const auto& [radius] = disk;
  return std::tie(radius);
}

// The members of a cylinder light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Cylinder& cylinder) {
  const auto& [length, radius] = cylinder;
  return std::tie(length, radius);
}

// The members of a distant light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Distant& distant) {
  const auto& [angular_diameter] = distant;
  return std::tie(angular_diameter);
}

// The members of a dome light's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Dome& dome) {
  const auto& [texture, format, orientation, portals] = dome;
  return std::tie(texture, format, orientation, portals);
}

// The members of a portal's shape, in order (see
// include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light::Portal& portal) {
  const auto& [width, height] = portal;
  return std::tie(width, height);
}

// The members of a light, in order (see include/umbra/device/members.h).
[[nodiscard]] inline auto Members(const Light& light) {
  const auto& [id, path, shape, intensity, exposure, normalization, color,
               color_temperature, cone_angle, ies_profile, instances,
               tilt_factors] = light;
  return std::tie(id, path, shape, intensity, exposure, normalization, color,
                  color_temperature, cone_angle, ies_profile, instances,
                  tilt_factors);
}

// The name of each shape of a light, in the order of Light::Shape.
inline constexpr std::array<std::string_view, 7> kLightShapeNames = {
    "sphere", "rect", "disk", "cylinder", "distant", "dome", "portal",
};
static_assert(kLightShapeNames.size() == std::variant_size_v<Light::Shape>);

}  // namespace umbra::device

UMBRA_ASSUME_NONNULL_END
