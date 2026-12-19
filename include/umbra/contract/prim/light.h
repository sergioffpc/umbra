// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A light: an emitter of one of six shapes, or a portal. Its instances place
// it in the world.
//
// Read in the units and conventions of render data: see
// include/umbra/contract/prim/render_data.h.

#pragma once

#include <array>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>

#include "umbra/base/colorimetry/color.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/prim/emission.h"
#include "umbra/contract/prim/instance.h"
#include "umbra/contract/prim/prim_id.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::prim {

// How the texture of a dome light maps onto the directions around it.
enum class DomeTextureFormat : std::uint8_t {
  // As the file says, or latlong when the file says nothing.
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

// Whether a sphere light emits from its surface or from its center.
enum class SphereKind : std::uint8_t {
  // From its whole surface, outward.
  kSurface,
  // From its center alone, as a point, with the power of the sphere of its
  // radius (UsdLux's treatAsPoint). See
  // include/umbra/render/backend/light/emitter.h.
  kPoint,
};

// An IES profile (IESNA LM-63), in type C photometry, with its symmetries
// unfolded. It holds the luminous intensity a light emits in each direction,
// as the file measures it. The samples lie on a grid of vertical and
// horizontal angles.
struct IesProfile {
  // The vertical angles, ascending, within [0, π]. 0 is the profile's
  // nadir.
  std::span<const base::quantity::Radians<float>> vertical_angles;
  // The horizontal angles, ascending, within [0, 2π].
  std::span<const base::quantity::Radians<float>> horizontal_angles;
  // The intensity at each pair of angles. Each horizontal angle holds one
  // value per vertical angle, one horizontal angle after another.
  std::span<const base::quantity::Candelas<float>> candelas;
  // The profile's power: its mean intensity over the sphere. The mean is
  // over the hemisphere when the vertical angles span about 90 degrees or
  // less.
  base::quantity::Candelas<float> power{0.0F};
  // With kNormalized, the profile's value is divided by its power
  // (shaping:ies:normalize). The profile then shapes the light's emission and
  // keeps the light's power. The candelas are held as measured either way.
  Normalization normalization = Normalization::kUnnormalized;
};

// The members of an IES profile, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const IesProfile& profile) {
  const auto& [vertical_angles, horizontal_angles, candelas, power,
               normalization] = profile;
  return std::tie(vertical_angles, horizontal_angles, candelas, power,
                  normalization);
}

// A light: an emitter of one of six shapes, or a portal. Its instances place
// it in the world. Every light lights every instance, and camera rays see
// every light.
//
// Light and shadow linking are not rendered. The render delegate warns of
// them and ignores them. Their design is
// docs/adr/0041-lights-link-and-prims-choose-their-rays.md.
//
// A light has no artistic control without a physical counterpart
// (docs/adr/0010-lights-are-physical.md). A portal keeps the default
// emission.
struct Light {
  // A sphere around its origin that emits outwards from its whole surface.
  // See include/umbra/render/backend/light/light_shapes.h for how rays meet the
  // shapes.
  struct Sphere {
    // From its center to its surface.
    base::quantity::Meters<double> radius{0.0};
    // Whether it emits from its surface or from its center.
    SphereKind kind = SphereKind::kSurface;
  };
  // A rectangle in its XY plane, centered on its origin, that emits toward
  // its -Z axis. A texture may color it.
  struct Rect {
    // Along X.
    base::quantity::Meters<double> width{0.0};
    // Along Y.
    base::quantity::Meters<double> height{0.0};
    // The texture across the rectangle, which multiplies its color. None
    // gives a uniform color.
    std::optional<TextureId> texture;
  };
  // A disk in its XY plane, centered on its origin, that emits toward its
  // -Z axis.
  struct Disk {
    // From its center to its rim.
    base::quantity::Meters<double> radius{0.0};
  };
  // A cylinder along its X axis, centered on its origin, without caps, that
  // emits outwards from its side.
  struct Cylinder {
    // Along X, from one end to the other.
    base::quantity::Meters<double> length{0.0};
    // From its axis to its side.
    base::quantity::Meters<double> radius{0.0};
  };
  // A light infinitely far away toward its +Z axis, such as the sun. It
  // shines toward -Z.
  struct Distant {
    // The angular diameter of the disk the light subtends. The sun seen from
    // the Earth subtends 0.53°. 0 gives parallel light, which casts hard
    // shadows.
    base::quantity::Radians<double> angular_diameter{0.0};
  };
  // The environment, infinitely far away. A texture may color it.
  struct Dome {
    // The image of the environment. None gives a uniform color.
    std::optional<TextureId> texture;
    // How the texture maps onto the directions around the dome.
    DomeTextureFormat format = DomeTextureFormat::kAutomatic;
    // The rotation from the dome's own frame to the light's space. In its own
    // frame, the dome's top pole is +Y and its texture maps as its format
    // says. The rotation aligns that pole with the stage's up axis, when the
    // stage asks for it.
    base::math::Transformd<base::math::Dome, base::math::Light> orientation;
    // The portals that guide the dome's sampling. Each is a light the device
    // holds, whose shape is a Portal.
    std::span<const LightId> portals;
  };
  // An opening, such as a window, through which domes shine. Each dome lists
  // its portals. A portal is a rectangle in its XY plane, centered on its
  // origin, that transmits toward its -Z axis. It only guides the domes'
  // sampling, and emits nothing.
  struct Portal {
    // Along X.
    base::quantity::Meters<double> width{0.0};
    // Along Y.
    base::quantity::Meters<double> height{0.0};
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
  // The luminance before the color: L = intensity · 2ᴱ, with E the
  // exposure below. See
  // include/umbra/render/frontend/delegate/light.h.
  base::quantity::Nits<float> intensity{1.0F};
  // The power of 2 that scales intensity: +1 stop doubles the light.
  base::quantity::Stops<float> exposure{0.0F};
  // Whether the emission is divided by the light's world-space area, or by
  // the solid angle of a distant light.
  Normalization normalization = Normalization::kUnnormalized;
  // The color the light emits, of the illuminant kind
  // (docs/adr/0007-spectral-rendering-from-acescg.md).
  base::colorimetry::Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The temperature of a blackbody whose spectrum multiplies the color. The
  // spectrum is normalized so that 6500 K is white. None leaves the color
  // alone. The temperature is never turned into RGB.
  std::optional<base::quantity::Kelvins<float>> color_temperature;
  // The half-angle of a cone around the light's -Z axis, in [0, π]. Outside
  // the cone the light emits nothing. π means no cone.
  base::quantity::Radians<float> cone_angle{std::numbers::pi_v<float>};
  // The IES profile that shapes its emission, if any.
  std::optional<IesProfile> ies_profile;
  // Its placements, without primvars. There is at least one.
  std::span<const LightInstance> instances;
  // The tilt factor of each instance, in the order of `instances`. It is how
  // the IES profile's TILT data scales the emission at the instance's
  // mounted inclination. It applies whether or not the profile is
  // normalized. It is 1 without an IES profile or without TILT data.
  std::span<const float> tilt_factors;
};

// The members of a sphere light's shape, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Light::Sphere& sphere) {
  const auto& [radius, kind] = sphere;
  return std::tie(radius, kind);
}

// The members of a rect light's shape, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Light::Rect& rect) {
  const auto& [width, height, texture] = rect;
  return std::tie(width, height, texture);
}

// The members of a disk light's shape, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Light::Disk& disk) {
  const auto& [radius] = disk;
  return std::tie(radius);
}

// The members of a cylinder light's shape, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Light::Cylinder& cylinder) {
  const auto& [length, radius] = cylinder;
  return std::tie(length, radius);
}

// The members of a distant light's shape, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Light::Distant& distant) {
  const auto& [angular_diameter] = distant;
  return std::tie(angular_diameter);
}

// The members of a dome light's shape, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Light::Dome& dome) {
  const auto& [texture, format, orientation, portals] = dome;
  return std::tie(texture, format, orientation, portals);
}

// The members of a portal's shape, in order (see
// include/umbra/contract/prim/members.h).
[[nodiscard]] inline auto Members(const Light::Portal& portal) {
  const auto& [width, height] = portal;
  return std::tie(width, height);
}

// The members of a light, in order (see include/umbra/contract/prim/members.h).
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

}  // namespace umbra::contract::prim

UMBRA_ASSUME_NONNULL_END
