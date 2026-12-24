// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the change set check records each prim it holds, and makes one digest of
// all of them. src/device/validation/check_state.h explains what a record
// holds, and why the digest names each prim by a key and not by its id.
//
// StateDigest goes through the kinds one after the other. For each kind:
//
// 1. It finds the key of each prim held.
// 2. It makes the resolved digest of the prim. This is a digest of two things:
//    the digest in the prim's record, and the keys of the prims whose ids that
//    digest left out. The ids are in the order that they were met.
// 3. It sorts the prims by key.
// 4. It takes the number of prims, and then the key and the resolved digest of
//    each. The number comes first, so that the last prim of one kind is never
//    taken for the first prim of the next.

#include "check_state.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "check_digest.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/memory/id_table.h"

namespace umbra::device::validation::internal {
namespace {

// The portals that `shape` names: those of a dome light, and none for any other
// shape.
std::vector<contract::prim::LightId> PortalsOf(
    const contract::prim::Light::Shape& shape) {
  const auto* const dome = std::get_if<contract::prim::Light::Dome>(&shape);
  return dome == nullptr ? std::vector<contract::prim::LightId>()
                         : std::vector<contract::prim::LightId>(
                               dome->portals.begin(), dome->portals.end());
}

// The key of a texture: its file and its color space, with a newline between
// them.
std::string KeyOf(const TextureRecord& record) {
  return record.file + '\n' + record.color_space;
}

// The key of any other prim: its path.
template <typename Record>
std::string KeyOf(const Record& record) {
  return record.path;
}

// The key of the prim that `state` holds under the id `prim`. The key is empty
// when no prim holds that id.
template <contract::prim::PrimId Id>
std::string KeyOf(const State& state, Id prim) {
  const auto find = [prim](const auto& table) -> std::string {
    const auto* const record = table.Find(prim);
    return record == nullptr ? std::string() : KeyOf(*record);
  };
  if constexpr (std::is_same_v<Id, contract::prim::PrototypeId>) {
    return find(state.prototypes);
  } else if constexpr (std::is_same_v<Id, contract::prim::LightId>) {
    return find(state.lights);
  } else if constexpr (std::is_same_v<Id, contract::prim::MaterialId>) {
    return find(state.materials);
  } else if constexpr (std::is_same_v<Id, contract::prim::CameraId>) {
    return find(state.cameras);
  } else {
    return find(state.textures);
  }
}

// The resolved digest of `digested`: a digest of its digest, and of the key in
// `state` of each id that it met, in order.
Digest Resolved(const Digested& digested, const State& state) {
  Hasher resolved;
  resolved.Value(digested.digest);
  for (const Reference& reference : digested.references) {
    resolved.Text(std::visit([&state](auto prim) { return KeyOf(state, prim); },
                             reference));
  }
  return resolved.digest();
}

// The resolved digest of a prototype: a digest of the resolved digests of its
// members, in order.
Digest Resolved(const PrototypeRecord& record, const State& state) {
  Hasher resolved;
  for (const Digested& member : record.members) {
    resolved.Value(Resolved(member, state));
  }
  return resolved.digest();
}

// The resolved digest of any other prim.
template <typename Record>
Digest Resolved(const Record& record, const State& state) {
  return Resolved(record.digest, state);
}

// The key and the resolved digest of each prim of `table`, sorted by key. These
// are steps 1 to 3 of StateDigest.
template <typename Record, typename Id>
std::vector<std::pair<std::string, Digest>> Entries(
    const memory::IdTable<Record, Id>& table, const State& state) {
  std::vector<std::pair<std::string, Digest>> entries;
  table.ForEach([&](Id /*id*/, const Record& record) {
    entries.emplace_back(KeyOf(record), Resolved(record, state));
  });
  std::ranges::sort(entries);
  return entries;
}

// Hashes the number of `entries`, then each key and digest. This is step 4 of
// StateDigest.
void HashEntries(std::span<const std::pair<std::string, Digest>> entries,
                 Hasher& hasher) {
  hasher.Value(entries.size());
  for (const auto& [key, digest] : entries) {
    hasher.Text(key);
    hasher.Value(digest);
  }
}

}  // namespace

void Record(const contract::prim::Prototype& prototype,
            contract::prim::ChangeFlags changes, PrototypeRecord& record) {
  record.path = prototype.path;
  if (contract::prim::HasAny(changes,
                             contract::prim::ChangeFlags::kPoints |
                                 contract::prim::ChangeFlags::kTopology)) {
    record.points = prototype.points.front().size();
  }
  if (contract::prim::HasAny(changes, contract::prim::ChangeFlags::kTopology)) {
    record.faces = prototype.face_vertex_counts.size();
    record.triangles = prototype.triangles.size();
  }
  if (contract::prim::HasAny(changes,
                             contract::prim::ChangeFlags::kMaterials)) {
    record.materials.assign(prototype.materials.begin(),
                            prototype.materials.end());
  }
  auto digests = std::apply(
      [](const auto&... members) { return std::array{DigestOf(members)...}; },
      contract::prim::Members(prototype));
  for (auto&& [held, given, flags] : std::views::zip(
           record.members, digests, contract::prim::kPrototypeMemberChanges)) {
    if (contract::prim::HasAny(changes, flags)) {
      held = std::move(given);
    }
  }
}

LightRecord RecordOf(const contract::prim::Light& light) {
  return {
      .path = std::string(light.path),
      .shape = light.shape.index(),
      .portals = PortalsOf(light.shape),
      .digest = DigestOf(light),
  };
}

MaterialRecord RecordOf(const contract::prim::MaterialNetwork& material) {
  return {.path = std::string(material.path), .digest = DigestOf(material)};
}

CameraRecord RecordOf(const contract::prim::Camera& camera) {
  return {.path = std::string(camera.path), .digest = DigestOf(camera)};
}

TextureRecord RecordOf(const contract::prim::Texture& texture) {
  return {
      .file = std::string(texture.file),
      .color_space = std::string(texture.color_space),
      .digest = DigestOf(texture),
  };
}

Digest StateDigest(const State& state) {
  Hasher hasher;
  HashEntries(Entries(state.textures, state), hasher);
  HashEntries(Entries(state.cameras, state), hasher);
  HashEntries(Entries(state.materials, state), hasher);
  HashEntries(Entries(state.lights, state), hasher);
  HashEntries(Entries(state.prototypes, state), hasher);
  return hasher.digest();
}

}  // namespace umbra::device::validation::internal
