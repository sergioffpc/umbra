// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the change set check checks the content of a material network, a
// light, a camera and a texture: see src/device/check_replaced_prims.h.

#include "check_replaced_prims.h"

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "check_prototype.h"
#include "check_result.h"
#include "check_state.h"
#include "umbra/device/render_data.h"
#include "umbra/math/spaces.h"

namespace umbra::device::internal {
namespace {

// Fails, naming `owner`, when `texture` is not held.
Checked CheckTextureHeld(TextureId texture, const Textures& textures,
                         std::string_view owner) {
  if (!textures.Contains(texture)) {
    return Inconsistent(std::format("{}: texture {} is not held", owner,
                                    std::to_underlying(texture)));
  }
  return {};
}

// Checks a parameter of a node: a texture it names is held, and an array
// of numbers is aligned. Other values need no check.
Checked CheckParameter(const Parameter& parameter, const Textures& textures,
                       std::string_view owner) {
  const std::string what = std::format("parameter {}", parameter.name);
  return std::visit(
      [&]<typename T>(const T& value) -> Checked {
        if constexpr (std::is_same_v<T, TextureId>) {
          return CheckTextureHeld(value, textures, owner);
        } else if constexpr (std::is_same_v<T, std::span<const float>> ||
                             std::is_same_v<T, std::span<const std::int32_t>>) {
          return CheckAligned(value, owner, what);
        } else {
          return {};
        }
      },
      parameter.value);
}

// Checks a node, named `name`, of a material of `nodes` nodes: its inputs
// come from nodes of the material, and its textures are held.
Checked CheckNode(const MaterialNode& node, std::size_t nodes,
                  const Textures& textures, std::string_view name) {
  for (const Connection& connection : node.connections) {
    if (connection.node >= nodes) {
      return Inconsistent(std::format("{}: input {} comes from node {}, of {}",
                                      name, connection.input, connection.node,
                                      nodes));
    }
  }
  for (const Parameter& parameter : node.parameters) {
    if (auto checked = CheckParameter(parameter, textures, name);
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// The texture of a light's shape, if any: only a rect and a dome have one.
std::optional<TextureId> TextureOf(const Light::Shape& shape) {
  if (const auto* const rect = std::get_if<Light::Rect>(&shape)) {
    return rect->texture;
  }
  if (const auto* const dome = std::get_if<Light::Dome>(&shape)) {
    return dome->texture;
  }
  return std::nullopt;
}

// Checks the IES profile of a light, if any: its candelas fill its grid of
// angles, one per vertical angle at each horizontal angle, and its arrays
// are aligned (see src/delegate/ies_profile.h).
Checked CheckIesProfile(const std::optional<IesProfile>& profile,
                        std::string_view owner) {
  if (!profile.has_value()) {
    return {};
  }
  const std::size_t angles =
      profile->vertical_angles.size() * profile->horizontal_angles.size();
  if (profile->candelas.size() != angles) {
    return Inconsistent(
        std::format("{}: its IES profile has {} candelas for {} angles", owner,
                    profile->candelas.size(), angles));
  }
  for (const auto& [numbers, what] : {
           std::pair{profile->vertical_angles, "IES vertical angles"},
           std::pair{profile->horizontal_angles, "IES horizontal angles"},
           std::pair{profile->candelas, "IES candelas"},
       }) {
    if (auto aligned = CheckAligned(numbers, owner, what);
        !aligned.has_value()) {
      return aligned;
    }
  }
  return {};
}

}  // namespace

Checked CheckMaterial(const MaterialNetwork& material,
                      const Textures& textures) {
  const std::string owner = std::format(
      "material {} ({})", std::to_underlying(material.id), material.path);
  const std::size_t nodes = material.nodes.size();
  if (material.surface.node >= nodes) {
    return Inconsistent(std::format("{}: its surface is node {}, of {}", owner,
                                    material.surface.node, nodes));
  }
  for (const MaterialNode& node : material.nodes) {
    if (auto checked = CheckNode(node, nodes, textures,
                                 std::format("{}, node {}", owner, node.name));
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

Checked CheckLight(const Light& light, const Textures& textures) {
  const std::string owner =
      std::format("light {} ({})", std::to_underlying(light.id), light.path);
  if (const std::optional<TextureId> texture = TextureOf(light.shape)) {
    if (auto held = CheckTextureHeld(*texture, textures, owner);
        !held.has_value()) {
      return held;
    }
  }
  for (const LightInstance& instance : light.instances) {
    if (!instance.primvars.empty()) {
      return Inconsistent(std::format("{}: an instance has primvars", owner));
    }
  }
  if (auto checked = CheckIesProfile(light.ies_profile, owner);
      !checked.has_value()) {
    return checked;
  }
  if (light.tilt_factors.size() != light.instances.size()) {
    return Inconsistent(std::format("{}: {} tilt factors for {} instances",
                                    owner, light.tilt_factors.size(),
                                    light.instances.size()));
  }
  if (auto aligned = CheckAligned(light.tilt_factors, owner, "tilt factors");
      !aligned.has_value()) {
    return aligned;
  }
  return CheckInstances<math::Light>(light.instances, owner);
}

Checked CheckCamera(const Camera& camera) {
  const std::string owner =
      std::format("camera {} ({})", std::to_underlying(camera.id), camera.path);
  if (camera.camera_to_world.empty()) {
    return Inconsistent(std::format("{}: no transform", owner));
  }
  return CheckAligned(camera.camera_to_world, owner, "transforms");
}

Checked CheckTexture(const Texture& texture) {
  const std::string owner = std::format(
      "texture {} ({})", std::to_underlying(texture.id), texture.file);
  if (!texture.file.starts_with('/')) {
    return Inconsistent(std::format("{}: its file is not absolute", owner));
  }
  if (texture.color_space.empty()) {
    return Inconsistent(std::format("{}: no color space", owner));
  }
  return {};
}

}  // namespace umbra::device::internal
