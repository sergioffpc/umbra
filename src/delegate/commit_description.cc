// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the description of a commit is counted from its change set.
// src/delegate/commit_description.h says what it describes, and when.
//
// 1. Name the settings, their camera, and each product with its render
//    vars.
// 2. Over the prototypes added, count their triangles, their instances and
//    the names of their primvars.
// 3. Count the materials added by kind, and the files of the textures they
//    read. Count the prototypes whose own material is the display color
//    material.
// 4. Count the lights added by shape, one per instance, the most first.
// 5. Count what moves:
//    - a prototype with more than one array of points;
//    - an instance with more than one transform;
//    - the most motion samples of any of them, cameras included.
// 6. Count the prims updated and removed, of every kind.

#include "commit_description.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <functional>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "ledger.h"
#include "umbra/core/number_format.h"
#include "umbra/core/plural.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/change_set.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/render_data.h"

namespace umbra::delegate::internal {
namespace {

// Names a product's file and its render vars, as in
// "render/beauty.0012.exr [color, depth]".
std::string DescribeProduct(const RenderProduct& product) {
  std::string vars;
  for (const RenderVar& var : product.vars) {
    vars += vars.empty() ? var.name : ", " + var.name;
  }
  return std::format("{} [{}]", product.file, vars);
}

// Counts the geometry added, as in "1.24M triangles in 3.4k meshes,
// 18 primvars, 2.1M instances of 3.4k prototypes". The primvars are counted
// by name. A prototype holds its normals apart, and they are not counted.
std::string DescribeGeometry(const device::ChangeSet& changes) {
  std::size_t triangles = 0;
  std::size_t instances = 0;
  std::set<std::string_view> primvars;
  for (const device::Prototype& prototype : changes.prototypes.added) {
    triangles += prototype.triangles.size();
    instances += prototype.instances.size();
    for (const device::Primvar& primvar : prototype.primvars) {
      primvars.insert(primvar.name);
    }
  }
  const std::size_t meshes = changes.prototypes.added.size();
  return std::format(
      "{} {} in {} {}, {} {}, {} {} of {} {}", core::FormatCount(triangles),
      core::Plural(triangles, "triangle", "triangles"),
      core::FormatCount(meshes), core::Plural(meshes, "mesh", "meshes"),
      core::FormatCount(primvars.size()),
      core::Plural(primvars.size(), "primvar", "primvars"),
      core::FormatCount(instances),
      core::Plural(instances, "instance", "instances"),
      core::FormatCount(meshes),
      core::Plural(meshes, "prototype", "prototypes"));
}

// The kinds of material the debug line counts.
struct MaterialKinds {
  // Networks of MaterialX nodes whose surface is not a UsdPreviewSurface.
  std::size_t materialx = 0;
  // Networks whose surface is a UsdPreviewSurface node.
  std::size_t preview_surface = 0;
  // Networks with an .oso shader among their nodes.
  std::size_t osl = 0;
};

// Counts `material` into `kinds`. It is OSL when a node is an .oso shader.
// It is UsdPreviewSurface when its surface is one. It is MaterialX
// otherwise.
void CountKind(const device::MaterialNetwork& material, MaterialKinds& kinds) {
  if (std::ranges::any_of(material.nodes, [](const device::MaterialNode& node) {
        return node.kind == device::ShaderKind::kOsl;
      })) {
    ++kinds.osl;
  } else if (material.nodes.subspan(material.surface.node).front().shader ==
             "ND_UsdPreviewSurface_surfaceshader") {
    ++kinds.preview_surface;
  } else {
    ++kinds.materialx;
  }
}

// Names the kinds counted, as in "MaterialX 40, UsdPreviewSurface 15,
// OSL 2". A kind with a count of 0 is left out.
std::string DescribeKinds(const MaterialKinds& kinds) {
  const auto named = std::to_array<std::pair<std::string_view, std::size_t>>({
      {"MaterialX", kinds.materialx},
      {"UsdPreviewSurface", kinds.preview_surface},
      {"OSL", kinds.osl},
  });
  std::string counts;
  for (const auto& [name, count] : named) {
    if (count > 0) {
      counts += std::format("{}{} {}", counts.empty() ? "" : ", ", name,
                            core::FormatCount(count));
    }
  }
  return counts;
}

// Counts the prototypes added whose own material is `display_color`, the
// display color material.
std::size_t CountOnDisplayColor(
    const device::ChangeSet& changes,
    std::optional<device::MaterialId> display_color) {
  return static_cast<std::size_t>(std::ranges::count_if(
      changes.prototypes.added, [&](const device::Prototype& prototype) {
        return !prototype.materials.empty() &&
               prototype.materials.front() == display_color;
      }));
}

// Inserts into `read` the ids of the textures `node` reads.
void InsertTextureIds(const device::MaterialNode& node,
                      std::set<device::TextureId>& read) {
  for (const device::Parameter& parameter : node.parameters) {
    if (const auto* const texture =
            std::get_if<device::TextureId>(&parameter.value)) {
      read.insert(*texture);
    }
  }
}

// The files of the textures that the materials added by `changes` read.
// Each texture id is looked up in `textures`.
std::set<std::string_view> MaterialTextures(const device::ChangeSet& changes,
                                            const HeldTextures& textures) {
  std::set<device::TextureId> read;
  for (const device::MaterialNetwork& material : changes.materials.added) {
    for (const device::MaterialNode& node : material.nodes) {
      InsertTextureIds(node, read);
    }
  }
  std::set<std::string_view> files;
  for (const auto& [texture, held] : textures) {
    if (read.contains(held.id)) {
      files.insert(texture.file);
    }
  }
  return files;
}

// Counts the materials added, as in "57 materials (MaterialX 40,
// UsdPreviewSurface 15, OSL 2), 210 textures, 300 meshes on displayColor".
// The textures are counted by file.
std::string DescribeMaterials(const device::ChangeSet& changes,
                              const HeldTextures& textures,
                              std::optional<device::MaterialId> display_color) {
  MaterialKinds kinds;
  for (const device::MaterialNetwork& material : changes.materials.added) {
    CountKind(material, kinds);
  }
  const std::string counts = DescribeKinds(kinds);
  const std::size_t texture_count = MaterialTextures(changes, textures).size();
  const std::size_t materials = changes.materials.added.size();
  const std::size_t on_display_color =
      CountOnDisplayColor(changes, display_color);
  return std::format("{} {}{}, {} {}, {} {} on displayColor",
                     core::FormatCount(materials),
                     core::Plural(materials, "material", "materials"),
                     counts.empty() ? "" : std::format(" ({})", counts),
                     core::FormatCount(texture_count),
                     core::Plural(texture_count, "texture", "textures"),
                     core::FormatCount(on_display_color),
                     core::Plural(on_display_color, "mesh", "meshes"));
}

// Counts the lights added by kind, as in "14 lights (rect 8, sphere 4,
// distant 1, dome 1)". Each instance counts as one light. The kind with the
// most lights comes first.
std::string DescribeLights(const device::ChangeSet& changes) {
  constexpr auto kKinds = device::kLightShapeNames;
  std::array<std::size_t, kKinds.size()> counts{};
  std::size_t lights = 0;
  for (const device::Light& light : changes.lights.added) {
    counts.at(light.shape.index()) += light.instances.size();
    lights += light.instances.size();
  }
  // Order the shapes by their count, most first. A stable sort keeps ties
  // in the order of kLightShapeNames.
  std::array<std::size_t, kKinds.size()> order{};
  std::ranges::iota(order, std::size_t{0});
  std::ranges::stable_sort(
      order, std::ranges::greater{},
      [&counts](std::size_t kind) { return counts.at(kind); });
  std::string kinds;
  for (const std::size_t kind : order) {
    if (counts.at(kind) > 0) {
      kinds += std::format("{}{} {}", kinds.empty() ? "" : ", ",
                           kKinds.at(kind), core::FormatCount(counts.at(kind)));
    }
  }
  return std::format("{} {}{}", core::FormatCount(lights),
                     core::Plural(lights, "light", "lights"),
                     kinds.empty() ? "" : std::format(" ({})", kinds));
}

// The motion of what the debug line counts. It holds how many things move,
// and the most motion samples of any.
struct MotionCount {
  // How many of what was counted have more than one motion sample.
  std::size_t moving = 0;
  // The most motion samples of any. It is 1 when nothing moves.
  std::size_t samples = 1;

  // Counts something with `count` motion samples.
  void Add(std::size_t count) {
    moving += count > 1 ? 1 : 0;
    samples = std::max(samples, count);
  }
};

// Describes the motion, as in "shutter -0.25..0.25, 1.2k moving (max 4
// samples)". It counts the prototypes whose points move, and the instances
// that move, of prototypes and of lights. It gives the most motion samples
// of any of them or of a camera.
std::string DescribeMotion(const device::ChangeSet& changes,
                           const device::Shutter& shutter) {
  MotionCount motion;
  for (const device::Prototype& prototype : changes.prototypes.added) {
    motion.Add(prototype.points.size());
    for (const device::Instance& instance : prototype.instances) {
      motion.Add(instance.to_world.size());
    }
  }
  for (const device::Light& light : changes.lights.added) {
    for (const device::LightInstance& instance : light.instances) {
      motion.Add(instance.to_world.size());
    }
  }
  for (const device::Camera& camera : changes.cameras.added) {
    motion.samples = std::max(motion.samples, camera.camera_to_world.size());
  }
  return std::format("shutter {}..{}, {} moving (max {} {})", shutter.open,
                     shutter.close, core::FormatCount(motion.moving),
                     motion.samples,
                     core::Plural(motion.samples, "sample", "samples"));
}

// The number of prims `changes` updates. Textures are never updated.
std::size_t CountUpdated(const device::ChangeSet& changes) {
  return changes.prototypes.updated.size() + changes.lights.updated.size() +
         changes.materials.updated.size() + changes.cameras.updated.size();
}

// The number of prims `changes` removes, textures included.
std::size_t CountRemoved(const device::ChangeSet& changes) {
  return changes.prototypes.removed.size() + changes.lights.removed.size() +
         changes.materials.removed.size() + changes.cameras.removed.size() +
         changes.textures.removed.size();
}

}  // namespace

std::string Describe(const RenderSettings& settings,
                     const device::ChangeSet& changes,
                     const device::Shutter& shutter,
                     const Description& description) {
  std::string products;
  for (const RenderProduct& product : settings.products) {
    products += (products.empty() ? "" : ", ") + DescribeProduct(product);
  }
  const std::size_t count = settings.products.size();
  const std::size_t updated = CountUpdated(changes);
  return std::format(
      "settings {}, camera {}, {} {}: {}, {}, {}, {}, {}, {} {} updated, {} "
      "removed",
      settings.path, description.camera, count,
      core::Plural(count, "product", "products"), products,
      DescribeGeometry(changes),
      DescribeMaterials(changes, *description.textures,
                        description.display_color),
      DescribeLights(changes), DescribeMotion(changes, shutter),
      core::FormatCount(updated), core::Plural(updated, "prim", "prims"),
      core::FormatCount(CountRemoved(changes)));
}

}  // namespace umbra::delegate::internal
