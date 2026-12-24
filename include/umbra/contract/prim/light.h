// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A light, as a device receives it: a lamp of one of six shapes, or a portal.
// This file owns what a portal is.
//
// Between the host and the devices, the light is a description: a shape, how
// bright it is, and where it stands. Each device works out from it how much
// light every instance sends (include/umbra/render/backend/light/emitter.h).
// include/umbra/render/frontend/delegate/light.h explains the units of light
// and how a scene says how bright a light is.
//
// The shapes. Each is defined in the light's own space, around its origin, and
// each instance carries it into the world:
//
//   shape      where it is                 where it shines
//   Sphere     around the origin           outward, or from its center
//   Rect       flat, across Z              toward -Z
//   Disk       flat, across Z              toward -Z
//   Cylinder   along X, without caps       outward
//   Distant    infinitely far, toward +Z   toward -Z, as the sun does
//   Dome       infinitely far, all around  inward, as the sky does
//   Portal     flat, across Z              nowhere: it emits nothing
//
// Portals. Picture a room that is lit by the sky through one window. The sky is
// a dome light, and it shines from all around.
//
// The problem. To light a point of the room, a renderer picks directions at
// random, and looks whether the sky is there. Nearly all of them end at a wall:
//
//    ┏━━━━━━━━━━━━━━━━━┓
//    ┃ ✕      ✕      ✕ ┃      ✕ a direction that a wall stops
//    ┃   ╲    │    ╱   ┃
//    ┃     ╲  │  ╱     ┃
//    ┃ ✕──────●────────┆──▶   the sky, through the window
//    ┃                 ┃
//    ┗━━━━━━━━━━━━━━━━━┛
//
// Suppose that the window has 1 m² and is 3 m away. Out of all the directions
// around the point, about 1 in 113 goes through it. The other 112 find no
// light. Some pixels find the window more often than others by chance, and the
// image is grainy.
//
// The solution. A portal is a rectangle that the scene puts in the window. It
// says: the light of this dome comes in here. A renderer that knows it can pick
// directions through the rectangle alone. The mean brightness is the same, and
// the image is less grainy. So a portal is a hint. It adds no light, and rays
// do not meet it.
//
// What umbra does with portals. The render frontend gives each dome the ids of
// its portals, and the devices hold them. No device samples with them:
// directions toward a dome are drawn from all around
// (include/umbra/render/backend/light/infinite_lights.h). An image comes out
// the same with portals and without.
//
// What else is not rendered. The devices do not read the textures of rects and
// domes, and they spread the light of an IES profile evenly
// (include/umbra/render/backend/light/emitter.h).
//
// The numbers follow the conventions of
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

// How the image of a dome light is laid out: which place in the image shows
// which direction of the sky. The devices hold it, and read no texture.
enum class DomeTextureFormat : std::uint8_t {
  // As the file says, or latlong when the file says nothing.
  kAutomatic,
  // As a map of the world is: around the horizon across, and from straight up
  // to straight down in height. OpenEXR defines it (ENVMAP_LATLONG).
  kLatlong,
  // A picture of a mirror ball that reflects everything around it, taken with
  // parallel rays.
  kMirroredBall,
  // Round, as kMirroredBall. The distance from the center of the image grows
  // evenly with the angle, so the rim is less squeezed.
  kAngular,
  // The six faces of a cube around the viewer, unfolded into an upright cross.
  kCubeMapVerticalCross,
};

// Whether a sphere light emits from its surface or from its center.
enum class SphereKind : std::uint8_t {
  // From its whole surface, outward.
  kSurface,
  // From its center alone, as a point (UsdLux's treatAsPoint). It sends out as
  // much light as the whole sphere of its radius would
  // (include/umbra/render/backend/light/emitter.h).
  kPoint,
};

// An IES profile: a measured table of how much light a real lamp sends in each
// direction. src/render/frontend/delegate/ies_profile.h explains the profile,
// its angles and its power. The table is filled in all around the lamp, also
// where the file leaves a part out by symmetry. A device uses the power alone.
struct IesProfile {
  // The vertical angles, ascending, within [0, π]. 0 is the direction the lamp
  // aims in, its nadir.
  std::span<const base::quantity::Radians<float>> vertical_angles;
  // The horizontal angles, around the line through the nadir, ascending, within
  // [0, 2π].
  std::span<const base::quantity::Radians<float>> horizontal_angles;
  // The intensity at each pair of angles. All the vertical angles of the first
  // horizontal angle come first, then those of the second, and so on. With 3
  // vertical angles, the value at vertical 2 and horizontal 1 is number
  // 1 · 3 + 2 = 5, counted from 0.
  std::span<const base::quantity::Candelas<float>> candelas;
  // The mean intensity over all directions. For a lamp that shines to one side,
  // whose vertical angles span no more than about 95.7°, it is the mean over
  // that half.
  base::quantity::Candelas<float> power{0.0F};
  // With kNormalized, the profile is divided by its power
  // (shaping:ies:normalize). It then says only how the light is spread, and not
  // how much there is. The candelas are held as measured either way.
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

// A light of one of six shapes, or a portal (see the top of this file).
//
// Every light lights everything. The camera sees every light too, but for the
// two that have no size to be seen, a point and a distant light of angle 0. A
// scene may ask that a lamp light only some things, or cast only some shadows,
// which is called light and shadow linking. umbra ignores that, with a warning
// (docs/adr/0041-lights-link-and-prims-choose-their-rays.md).
//
// The view has no setting that a real lamp could not have
// (docs/adr/0010-lights-are-physical.md). For a portal, the members that say
// how bright the light is keep their defaults, and nothing reads them.
struct Light {
  // A sphere around the origin. How rays meet the shapes is in
  // include/umbra/render/backend/light/light_shapes.h.
  struct Sphere {
    // From its center to its surface.
    base::quantity::Meters<double> radius{0.0};
    // Whether it emits from its surface or from its center.
    SphereKind kind = SphereKind::kSurface;
  };
  // A rectangle in the XY plane, centered on the origin, that shines toward -Z.
  struct Rect {
    // Along X.
    base::quantity::Meters<double> width{0.0};
    // Along Y.
    base::quantity::Meters<double> height{0.0};
    // The image across the rectangle, which multiplies its color. None gives
    // one color all over.
    std::optional<TextureId> texture;
  };
  // A disk in the XY plane, centered on the origin, that shines toward -Z.
  struct Disk {
    // From its center to its rim.
    base::quantity::Meters<double> radius{0.0};
  };
  // A tube along the X axis, centered on the origin and open at both ends, that
  // shines outward.
  struct Cylinder {
    // Along X, from one end to the other.
    base::quantity::Meters<double> length{0.0};
    // From its axis to its side.
    base::quantity::Meters<double> radius{0.0};
  };
  // A light infinitely far away toward +Z, such as the sun. It shines toward
  // -Z.
  struct Distant {
    // How wide the light looks, as the angle from edge to edge. The sun seen
    // from the Earth is 0.53° wide. With 0, all the light comes from one
    // direction, and shadows have hard edges.
    base::quantity::Radians<double> angular_diameter{0.0};
  };
  // The surroundings, infinitely far away all around, such as the sky.
  struct Dome {
    // The image of the surroundings. None gives one color all around.
    std::optional<TextureId> texture;
    // How that image is laid out.
    DomeTextureFormat format = DomeTextureFormat::kAutomatic;
    // The rotation from dome space to the light's space. In dome space, the top
    // of the image is always toward +Y (include/umbra/base/math/spaces.h). In a
    // scene whose up is Z, the rotation can bring the top of the sky there. It
    // does so when the scene asks for it.
    base::math::Transformd<base::math::Dome, base::math::Light> orientation;
    // The portals that its light comes in through. Each is a light that the
    // device holds, whose shape is a Portal. No device samples with them.
    std::span<const LightId> portals;
  };
  // An opening, such as a window, that domes shine through (see the top of this
  // file). It is a rectangle in the XY plane, centered on the origin. The light
  // of the dome passes toward -Z.
  struct Portal {
    // Along X.
    base::quantity::Meters<double> width{0.0};
    // Along Y.
    base::quantity::Meters<double> height{0.0};
  };
  // A shape with its sizes, in the light's own space.
  using Shape =
      std::variant<Sphere, Rect, Disk, Cylinder, Distant, Dome, Portal>;

  // Its id among the lights.
  LightId id{};
  // The path of its prim ("/World/key").
  std::string_view path;
  // Its shape.
  Shape shape;
  // How bright the light is before the exposure and the color.
  base::quantity::Nits<float> intensity{1.0F};
  // How often the intensity is doubled: 0 leaves it, 2 stops give four times
  // the light, and −1 gives half.
  base::quantity::Stops<float> exposure{0.0F};
  // Whether the light is divided by its size, so that it sends out as much at
  // any size (include/umbra/contract/prim/emission.h).
  Normalization normalization = Normalization::kUnnormalized;
  // The color of the light, which multiplies it. It becomes a spectrum as light
  // does, and not as the color of a surface
  // (docs/adr/0007-spectral-rendering-from-acescg.md).
  base::colorimetry::Color color{.rgb = {1.0F, 1.0F, 1.0F}};
  // The color temperature, which tints the light: a low one is orange, 6500 K
  // is white, and a high one is blue. It multiplies the color as a spectrum,
  // and is never turned into RGB. None leaves the color alone.
  std::optional<base::quantity::Kelvins<float>> color_temperature;
  // The angle between the -Z axis and the edge of the light's cone, in [0, π].
  // Beyond the edge, the light emits nothing, so a narrow cone makes a
  // spotlight. With π there is no edge. Distant lights and domes ignore it.
  base::quantity::Radians<float> cone_angle{std::numbers::pi_v<float>};
  // The IES profile of the lamp, if any.
  std::optional<IesProfile> ies_profile;
  // The places where it stands, at least one. None has primvars.
  std::span<const LightInstance> instances;
  // The tilt factor of each instance, in the order of `instances`. Some lamps
  // give less light when they are mounted at an angle, and the factor says how
  // much is left (include/umbra/render/frontend/ies/ies_tilt.h). It applies
  // whether or not the profile is normalized. It is 1 for a light without an
  // IES profile, or whose profile has no TILT data.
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
