// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the change set check checks a material, a light, a camera and a texture.
// src/device/validation/check_replaced_prims.h explains the rules. Each
// function goes through its rules in turn, and stops at the first one that is
// broken.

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
#include "umbra/base/math/spaces.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::validation::internal {
namespace {

// Fails, naming `owner`, when `texture` is not held.
Checked CheckTextureHeld(contract::prim::TextureId texture,
                         const Textures& textures, std::string_view owner) {
  if (!textures.Contains(texture)) {
    return Inconsistent(std::format("{}: texture {} is not held", owner,
                                    std::to_underlying(texture)));
  }
  return {};
}

// Checks a parameter of a node: the value of an input that no other node feeds.
// A texture must be held, and an array of numbers must be aligned. Any other
// value is right as it is.
Checked CheckParameter(const contract::prim::Parameter& parameter,
                       const Textures& textures, std::string_view owner) {
  const std::string what = std::format("parameter {}", parameter.name);
  return std::visit(
      [&]<typename T>(const T& value) -> Checked {
        if constexpr (std::is_same_v<T, contract::prim::TextureId>) {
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

// Checks a node, named `name`, of a material of `nodes` nodes. A connection
// names the node it comes from by position, which must be below `nodes`. Then
// each parameter is checked.
Checked CheckNode(const contract::prim::MaterialNode& node, std::size_t nodes,
                  const Textures& textures, std::string_view name) {
  for (const contract::prim::Connection& connection : node.connections) {
    if (connection.node.Position() >= nodes) {
      return Inconsistent(std::format("{}: input {} comes from node {}, of {}",
                                      name, connection.input,
                                      connection.node.Position(), nodes));
    }
  }
  for (const contract::prim::Parameter& parameter : node.parameters) {
    if (auto checked = CheckParameter(parameter, textures, name);
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

// The texture of a light's shape, if any. Only a rect and a dome have one.
std::optional<contract::prim::TextureId> TextureOf(
    const contract::prim::Light::Shape& shape) {
  if (const auto* const rect =
          std::get_if<contract::prim::Light::Rect>(&shape)) {
    return rect->texture;
  }
  if (const auto* const dome =
          std::get_if<contract::prim::Light::Dome>(&shape)) {
    return dome->texture;
  }
  return std::nullopt;
}

// Checks the IES profile of a light, if any. The profile is a table, with a row
// per horizontal angle and a column per vertical angle. Each cell is a
// brightness in candelas. So 3 vertical angles and 2 horizontal ones need 6
// candelas. Its arrays are aligned. src/render/frontend/delegate/ies_profile.h
// explains the profile.
Checked CheckIesProfile(
    const std::optional<contract::prim::IesProfile>& profile,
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
  return CheckAligned(profile->vertical_angles, owner, "IES vertical angles")
      .and_then([&] {
        return CheckAligned(profile->horizontal_angles, owner,
                            "IES horizontal angles");
      })
      .and_then([&] {
        return CheckAligned(profile->candelas, owner, "IES candelas");
      });
}

}  // namespace

Checked CheckMaterial(const contract::prim::MaterialNetwork& material,
                      const Textures& textures) {
  const std::string owner = std::format(
      "material {} ({})", std::to_underlying(material.id), material.path);
  const std::size_t nodes = material.nodes.size();
  if (material.surface.node.Position() >= nodes) {
    return Inconsistent(std::format("{}: its surface is node {}, of {}", owner,
                                    material.surface.node.Position(), nodes));
  }
  for (const contract::prim::MaterialNode& node : material.nodes) {
    if (auto checked = CheckNode(node, nodes, textures,
                                 std::format("{}, node {}", owner, node.name));
        !checked.has_value()) {
      return checked;
    }
  }
  return {};
}

Checked CheckLight(const contract::prim::Light& light,
                   const Textures& textures) {
  const std::string owner =
      std::format("light {} ({})", std::to_underlying(light.id), light.path);
  if (const std::optional<contract::prim::TextureId> texture =
          TextureOf(light.shape)) {
    if (auto held = CheckTextureHeld(*texture, textures, owner);
        !held.has_value()) {
      return held;
    }
  }
  for (const contract::prim::LightInstance& instance : light.instances) {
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
  return CheckInstances<base::math::Light>(light.instances, owner);
}

Checked CheckCamera(const contract::prim::Camera& camera) {
  const std::string owner =
      std::format("camera {} ({})", std::to_underlying(camera.id), camera.path);
  if (camera.camera_to_world.empty()) {
    return Inconsistent(std::format("{}: no transform", owner));
  }
  return CheckAligned(camera.camera_to_world, owner, "transforms");
}

Checked CheckTexture(const contract::prim::Texture& texture) {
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

}  // namespace umbra::device::validation::internal
