// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the prims of a change set are listed for an estimate, and how their users
// are found (include/umbra/device/pipeline/memory_estimate.h).
//
// 1. Each prim the change set adds becomes an entry, kind after kind, with its
//    path and the count of its instances.
// 2. A table by id, one per kind, gives each id's entry, and refuses an id
//    past its kind's count.
// 3. Each reference adds the prim that makes it to the users of the prim it
//    names, once: the materials of each prototype, the textures of each
//    material's parameters and of each light, and the portals of each dome.

#include "umbra/device/pipeline/memory_estimate.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"

namespace umbra::device::pipeline {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// The position of each id's entry among the prims, by id, of one kind. An id
// that the change set does not add has none.
template <typename Id>
class EntryTable {
 public:
  explicit EntryTable(contract::prim::IdCount<Id> count)
      : entries_(count.Value()) {}

  // Notes that `prim`'s entry is the one at `position`. Fails when `prim` is
  // not below the count.
  [[nodiscard]] std::expected<void, Error> Note(Id prim, std::size_t position) {
    const auto index = static_cast<std::size_t>(std::to_underlying(prim));
    if (index >= entries_.size()) {
      return std::unexpected(
          Error(ErrorCode::kInvalidArgument,
                std::format("id {} is not below its kind's count, {}", index,
                            entries_.size())));
    }
    entries_.at(index) = position;
    return {};
  }

  // The position of `prim`'s entry, or none.
  [[nodiscard]] std::optional<std::size_t> Find(Id prim) const {
    const auto index = static_cast<std::size_t>(std::to_underlying(prim));
    return index < entries_.size() ? entries_.at(index) : std::nullopt;
  }

 private:
  // See Find.
  std::vector<std::optional<std::size_t>> entries_;
};

// The tables of every kind. Only the lights, the materials and the textures
// are referred to by others.
struct EntryTables {
  EntryTable<contract::prim::PrototypeId> prototypes;
  EntryTable<contract::prim::LightId> lights;
  EntryTable<contract::prim::MaterialId> materials;
  EntryTable<contract::prim::TextureId> textures;
  EntryTable<contract::prim::CameraId> cameras;
};

// Whether `changes` adds every prim, and updates and removes none.
bool IsWhole(const contract::prim::ChangeSet& changes) {
  return changes.prototypes.updated.empty() &&
         changes.prototypes.removed.empty() && changes.lights.updated.empty() &&
         changes.lights.removed.empty() && changes.materials.updated.empty() &&
         changes.materials.removed.empty() && changes.cameras.updated.empty() &&
         changes.cameras.removed.empty() && changes.textures.updated.empty() &&
         changes.textures.removed.empty();
}

// The entry of `key` and `path`, placed `instances` times, with no bytes and
// no user.
PrimEstimate EntryOf(PrimKey key, std::string_view path,
                     std::size_t instances) {
  return {
      .prim = key,
      .path = std::string(path),
      .bytes = {},
      .users = {},
      .instances = contract::prim::InstanceCount(instances),
      .triangles = std::nullopt,
  };
}

// The entries of the kinds: a texture is named by its file, the prototypes
// and the lights have instances, and the prototypes have triangles.
PrimEstimate EntryOf(const contract::prim::Prototype& prototype) {
  PrimEstimate entry =
      EntryOf(prototype.id, prototype.path, prototype.instances.size());
  entry.triangles = contract::metric::TriangleCount(prototype.triangles.size());
  return entry;
}
PrimEstimate EntryOf(const contract::prim::Light& light) {
  return EntryOf(light.id, light.path, light.instances.size());
}
PrimEstimate EntryOf(const contract::prim::MaterialNetwork& material) {
  return EntryOf(material.id, material.path, 0);
}
PrimEstimate EntryOf(const contract::prim::Camera& camera) {
  return EntryOf(camera.id, camera.path, 0);
}
PrimEstimate EntryOf(const contract::prim::Texture& texture) {
  return EntryOf(texture.id, texture.file, 0);
}

// The entries of `views`, whose first goes at position `first` among the
// prims. Notes the position of each in `table`.
template <typename View, typename Id>
std::expected<std::vector<PrimEstimate>, Error> EntriesOf(
    std::span<const View> views, std::size_t first, EntryTable<Id>& table) {
  std::vector<PrimEstimate> entries;
  entries.reserve(views.size());
  for (const View& view : views) {
    if (auto noted = table.Note(view.id, first + entries.size());
        !noted.has_value()) {
      return std::unexpected(noted.error());
    }
    entries.push_back(EntryOf(view));
  }
  return entries;
}

// Adds `user` to the users of the entry of `used`, once. A prim that the
// change set does not add has no entry, and gets no user.
template <typename Id>
void AddUser(std::vector<PrimEstimate>& prims, const EntryTable<Id>& table,
             Id used, PrimKey user) {
  const std::optional<std::size_t> position = table.Find(used);
  if (!position.has_value()) {
    return;
  }
  std::vector<PrimKey>& users = prims.at(*position).users;
  if (!std::ranges::contains(users, user)) {
    users.push_back(user);
  }
}

// The texture that `parameter` names, if any.
std::optional<contract::prim::TextureId> TextureOf(
    const contract::prim::Parameter& parameter) {
  if (const auto* const texture =
          std::get_if<contract::prim::TextureId>(&parameter.value)) {
    return *texture;
  }
  return std::nullopt;
}

// The texture that `light`'s shape names, if any.
std::optional<contract::prim::TextureId> TextureOf(
    const contract::prim::Light& light) {
  if (const auto* const rect =
          std::get_if<contract::prim::Light::Rect>(&light.shape)) {
    return rect->texture;
  }
  if (const auto* const dome =
          std::get_if<contract::prim::Light::Dome>(&light.shape)) {
    return dome->texture;
  }
  return std::nullopt;
}

// Adds each prototype of `changes` to the users of the materials it binds.
void AddMaterialUsers(const contract::prim::ChangeSet& changes,
                      const EntryTables& tables,
                      std::vector<PrimEstimate>& prims) {
  for (const contract::prim::Prototype& prototype : changes.prototypes.added) {
    for (const contract::prim::MaterialId material : prototype.materials) {
      AddUser(prims, tables.materials, material, prototype.id);
    }
  }
}

// Adds `material` to the users of the textures its parameters name.
void AddTextureUsers(const contract::prim::MaterialNetwork& material,
                     const EntryTables& tables,
                     std::vector<PrimEstimate>& prims) {
  const auto parameters_of = [](const contract::prim::MaterialNode& node) {
    return node.parameters;
  };
  for (const contract::prim::Parameter& parameter :
       material.nodes | std::views::transform(parameters_of) |
           std::views::join) {
    if (const auto texture = TextureOf(parameter)) {
      AddUser(prims, tables.textures, *texture, material.id);
    }
  }
}

// Adds `light` to the users of the texture its shape names, and of the
// portals of a dome.
void AddLightUsers(const contract::prim::Light& light,
                   const EntryTables& tables,
                   std::vector<PrimEstimate>& prims) {
  if (const auto texture = TextureOf(light); texture.has_value()) {
    AddUser(prims, tables.textures, *texture, light.id);
  }
  const auto* const dome =
      std::get_if<contract::prim::Light::Dome>(&light.shape);
  const std::span<const contract::prim::LightId> portals =
      dome == nullptr ? std::span<const contract::prim::LightId>()
                      : dome->portals;
  for (const contract::prim::LightId portal : portals) {
    AddUser(prims, tables.lights, portal, light.id);
  }
}

// Adds the users that the references of `changes` make, through `tables`.
void AddUsers(const contract::prim::ChangeSet& changes,
              const EntryTables& tables, std::vector<PrimEstimate>& prims) {
  AddMaterialUsers(changes, tables, prims);
  for (const contract::prim::MaterialNetwork& material :
       changes.materials.added) {
    AddTextureUsers(material, tables, prims);
  }
  for (const contract::prim::Light& light : changes.lights.added) {
    AddLightUsers(light, tables, prims);
  }
}

}  // namespace

contract::metric::RangeByKind MemoryEstimate::ByKind() const {
  contract::metric::RangeByKind kinds = unowned;
  for (const PrimEstimate& prim : prims) {
    kinds += prim.bytes;
  }
  return kinds;
}

std::expected<MemoryEstimate, Error> ListPrims(
    const contract::prim::ChangeSet& changes) {
  if (!IsWhole(changes)) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              "an estimate takes a whole change set, which only adds prims"));
  }
  MemoryEstimate estimate;
  EntryTables tables{
      .prototypes = EntryTable(changes.ids.prototypes),
      .lights = EntryTable(changes.ids.lights),
      .materials = EntryTable(changes.ids.materials),
      .textures = EntryTable(changes.ids.textures),
      .cameras = EntryTable(changes.ids.cameras),
  };
  std::vector<PrimEstimate>& prims = estimate.prims;
  // Appends the entries of `views` to the prims, noted in `table`.
  const auto append = [&prims](auto views, auto& table) {
    return EntriesOf(views, prims.size(), table)
        .transform([&prims](std::vector<PrimEstimate> entries) {
          prims.insert(prims.end(), std::make_move_iterator(entries.begin()),
                       std::make_move_iterator(entries.end()));
        });
  };
  if (auto listed =
          append(changes.prototypes.added, tables.prototypes)
              .and_then(
                  [&] { return append(changes.lights.added, tables.lights); })
              .and_then([&] {
                return append(changes.materials.added, tables.materials);
              })
              .and_then(
                  [&] { return append(changes.cameras.added, tables.cameras); })
              .and_then([&] {
                return append(changes.textures.added, tables.textures);
              });
      !listed.has_value()) {
    return std::unexpected(listed.error());
  }
  AddUsers(changes, tables, prims);
  return estimate;
}

}  // namespace umbra::device::pipeline
