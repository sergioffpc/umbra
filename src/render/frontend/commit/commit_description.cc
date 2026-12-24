// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the description of a commit is counted from its change set.
// src/render/frontend/commit/commit_description.h says what it describes, and
// when.
//
// 1. Name the settings, their camera, and each product with its render vars.
// 2. Over the prototypes added, count their triangles, their instances and the
//    names of their primvars. A primvar is a named value that a mesh carries
//    over its surface (include/umbra/contract/prim/primvar.h).
// 3. Count the materials added by kind, and the files of the textures they
//    read. Count the prototypes whose own material is the display color
//    material.
// 4. Count the lights added by shape, one per instance, the most first.
// 5. Count what moves while the shutter is open:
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

#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/diagnostic/plural.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/delegate/render_settings.h"

namespace umbra::render::frontend::commit {
namespace {

// Names a product's file and its render vars, as in
// "render/beauty.0012.exr [color, depth]".
std::string DescribeProduct(const delegate::RenderProduct& product) {
  std::string vars;
  for (const delegate::RenderVar& var : product.vars) {
    vars += vars.empty() ? var.name : ", " + var.name;
  }
  return std::format("{} [{}]", product.file, vars);
}

// Counts the geometry added, as in "1.24M triangles in 3.4k meshes,
// 18 primvars, 2.1M instances of 3.4k prototypes". The primvars are counted
// by name. A prototype holds its normals apart, and they are not counted.
std::string DescribeGeometry(const contract::prim::ChangeSet& changes) {
  std::size_t triangles = 0;
  std::size_t instances = 0;
  std::set<std::string_view> primvars;
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    triangles += prototype.triangles.size();
    instances += prototype.instances.size();
    for (const contract::prim::Primvar& primvar : prototype.primvars) {
      primvars.insert(primvar.name);
    }
  }
  const std::size_t meshes = changes.prototypes.added.size();
  return std::format(
      "{} {} in {} {}, {} {}, {} {} of {} {}",
      base::diagnostic::FormatCount(triangles),
      base::diagnostic::Plural(triangles, "triangle", "triangles"),
      base::diagnostic::FormatCount(meshes),
      base::diagnostic::Plural(meshes, "mesh", "meshes"),
      base::diagnostic::FormatCount(primvars.size()),
      base::diagnostic::Plural(primvars.size(), "primvar", "primvars"),
      base::diagnostic::FormatCount(instances),
      base::diagnostic::Plural(instances, "instance", "instances"),
      base::diagnostic::FormatCount(meshes),
      base::diagnostic::Plural(meshes, "prototype", "prototypes"));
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
void CountKind(const contract::prim::MaterialNetwork& material,
               MaterialKinds& kinds) {
  if (std::ranges::any_of(
          material.nodes, [](const contract::prim::MaterialNode& node) {
            return node.kind == contract::prim::ShaderKind::kOsl;
          })) {
    ++kinds.osl;
  } else if (material.nodes.subspan(material.surface.node.Position())
                 .front()
                 .shader == "ND_UsdPreviewSurface_surfaceshader") {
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
                            base::diagnostic::FormatCount(count));
    }
  }
  return counts;
}

// Counts the prototypes added whose own material is `display_color`, the
// display color material.
std::size_t CountOnDisplayColor(
    const contract::prim::ChangeSet& changes,
    std::optional<contract::prim::MaterialId> display_color) {
  return static_cast<std::size_t>(std::ranges::count_if(
      changes.prototypes.added,
      [&](const contract::prim::Prototype& prototype) {
        return !prototype.materials.empty() &&
               prototype.materials.front() == display_color;
      }));
}

// Inserts into `read` the ids of the textures `node` reads.
void InsertTextureIds(const contract::prim::MaterialNode& node,
                      std::set<contract::prim::TextureId>& read) {
  for (const contract::prim::Parameter& parameter : node.parameters) {
    if (const auto* const texture =
            std::get_if<contract::prim::TextureId>(&parameter.value)) {
      read.insert(*texture);
    }
  }
}

// The files of the textures that the materials added by `changes` read.
// Each texture id is looked up in `textures`.
std::set<std::string_view> MaterialTextures(
    const contract::prim::ChangeSet& changes, const HeldTextures& textures) {
  std::set<contract::prim::TextureId> read;
  for (const contract::prim::MaterialNetwork& material :
       changes.materials.added) {
    for (const contract::prim::MaterialNode& node : material.nodes) {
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
std::string DescribeMaterials(
    const contract::prim::ChangeSet& changes, const HeldTextures& textures,
    std::optional<contract::prim::MaterialId> display_color) {
  MaterialKinds kinds;
  for (const contract::prim::MaterialNetwork& material :
       changes.materials.added) {
    CountKind(material, kinds);
  }
  const std::string counts = DescribeKinds(kinds);
  const std::size_t texture_count = MaterialTextures(changes, textures).size();
  const std::size_t materials = changes.materials.added.size();
  const std::size_t on_display_color =
      CountOnDisplayColor(changes, display_color);
  return std::format(
      "{} {}{}, {} {}, {} {} on displayColor",
      base::diagnostic::FormatCount(materials),
      base::diagnostic::Plural(materials, "material", "materials"),
      counts.empty() ? "" : std::format(" ({})", counts),
      base::diagnostic::FormatCount(texture_count),
      base::diagnostic::Plural(texture_count, "texture", "textures"),
      base::diagnostic::FormatCount(on_display_color),
      base::diagnostic::Plural(on_display_color, "mesh", "meshes"));
}

// Counts the lights added by kind, as in "14 lights (rect 8, sphere 4,
// distant 1, dome 1)". Each instance counts as one light. The kind with the
// most lights comes first.
std::string DescribeLights(const contract::prim::ChangeSet& changes) {
  constexpr auto kKinds = contract::prim::kLightShapeNames;
  std::array<std::size_t, kKinds.size()> counts{};
  std::size_t lights = 0;
  for (const contract::prim::Light& light : changes.lights.added) {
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
      kinds +=
          std::format("{}{} {}", kinds.empty() ? "" : ", ", kKinds.at(kind),
                      base::diagnostic::FormatCount(counts.at(kind)));
    }
  }
  return std::format("{} {}{}", base::diagnostic::FormatCount(lights),
                     base::diagnostic::Plural(lights, "light", "lights"),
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
std::string DescribeMotion(const contract::prim::ChangeSet& changes,
                           const contract::product::Shutter& shutter) {
  MotionCount motion;
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    motion.Add(prototype.points.size());
    for (const contract::prim::Instance& instance : prototype.instances) {
      motion.Add(instance.to_world.size());
    }
  }
  for (const contract::prim::Light& light : changes.lights.added) {
    for (const contract::prim::LightInstance& instance : light.instances) {
      motion.Add(instance.to_world.size());
    }
  }
  for (const contract::prim::Camera& camera : changes.cameras.added) {
    motion.samples = std::max(motion.samples, camera.camera_to_world.size());
  }
  // The line names the shutter's ends as USD authors them, bare numbers of
  // frames.
  return std::format(
      "shutter {}..{}, {} moving (max {} {})", shutter.open.Value(),
      shutter.close.Value(), base::diagnostic::FormatCount(motion.moving),
      motion.samples,
      base::diagnostic::Plural(motion.samples, "sample", "samples"));
}

// The number of prims `changes` updates. Textures are never updated.
std::size_t CountUpdated(const contract::prim::ChangeSet& changes) {
  return changes.prototypes.updated.size() + changes.lights.updated.size() +
         changes.materials.updated.size() + changes.cameras.updated.size();
}

// The number of prims `changes` removes, textures included.
std::size_t CountRemoved(const contract::prim::ChangeSet& changes) {
  return changes.prototypes.removed.size() + changes.lights.removed.size() +
         changes.materials.removed.size() + changes.cameras.removed.size() +
         changes.textures.removed.size();
}

}  // namespace

std::string Describe(const delegate::RenderSettings& settings,
                     const contract::prim::ChangeSet& changes,
                     const contract::product::Shutter& shutter,
                     const Description& description) {
  std::string products;
  for (const delegate::RenderProduct& product : settings.products) {
    products += (products.empty() ? "" : ", ") + DescribeProduct(product);
  }
  const std::size_t count = settings.products.size();
  const std::size_t updated = CountUpdated(changes);
  return std::format(
      "settings {}, camera {}, {} {}: {}, {}, {}, {}, {}, {} {} updated, {} "
      "removed",
      settings.path, description.camera, count,
      base::diagnostic::Plural(count, "product", "products"), products,
      DescribeGeometry(changes),
      DescribeMaterials(changes, *description.textures,
                        description.display_color),
      DescribeLights(changes), DescribeMotion(changes, shutter),
      base::diagnostic::FormatCount(updated),
      base::diagnostic::Plural(updated, "prim", "prims"),
      base::diagnostic::FormatCount(CountRemoved(changes)));
}

}  // namespace umbra::render::frontend::commit
