// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the change set check holds from the change sets before: a record of
// each prim, by id, in a table per kind.
//
// The check keeps no value of a prim, only a record of it:
//
// - its path;
// - the sizes that a later partial update is checked against;
// - the ids it refers to that its checks need;
// - a 64-bit FNV-1a digest of it. A prototype has one digest per member,
//   since its updates replace some of its members.
//
// The digest of the state hashes each prim under its key. The key is the
// prim's path, or a texture's file and color space. The ids that a record
// kept are resolved to the keys of the prims they name. Each kind's prims
// are sorted by key first. The render delegate assigns and reuses ids as it
// sees fit, so the ids never reach the digest.

#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "check_digest.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/members.h"
#include "umbra/contract/prim/render_data.h"
#include "umbra/device/memory/id_table.h"
#include "umbra/device/validation/change_set_check.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation::internal {

// What the check keeps of a prototype: its path, the sizes that its updates
// are checked against, its materials, and a digest of each of its members.
struct PrototypeRecord {
  // Its prim's path, which an update must repeat.
  std::string path;
  // The points of each motion sample. An update of its points alone must
  // keep this count, and its per-vertex primvars must count it.
  std::size_t points = 0;
  // Its source faces, which its per-face primvars must count.
  std::size_t faces = 0;
  // Its triangles, which its per-corner primvars and triangle materials
  // must count.
  std::size_t triangles = 0;
  // The ids of its materials, its own first, which must stay held.
  std::vector<contract::prim::MaterialId> materials;
  // The digest of each of its members, in the order of Prototype's member
  // list. An update replaces the digests that its flags name
  // (kPrototypeMemberChanges).
  std::array<Digested, contract::prim::kMemberCount<contract::prim::Prototype>>
      members{};
};

// What the check keeps of a light: its path, the index of its shape, a
// dome's portals, and its digest.
struct LightRecord {
  // Its prim's path.
  std::string path;
  // The index of its shape's alternative in Light::Shape, which tells a
  // portal from the other shapes.
  std::size_t shape = 0;
  // The portals of a dome light, by id. It is empty for every other light.
  std::vector<contract::prim::LightId> portals;
  // The digest of the light.
  Digested digest;
};

// The index of a portal in Light::Shape: what a dome's portal must hold.
constexpr std::size_t kPortalShape =
    contract::prim::Light::Shape(
        std::in_place_type<contract::prim::Light::Portal>)
        .index();

// What the check keeps of a material: its path and its digest.
struct MaterialRecord {
  // Its prim's path.
  std::string path;
  // The digest of the material network.
  Digested digest;
};

// What the check keeps of a camera: its path and its digest.
struct CameraRecord {
  // Its prim's path.
  std::string path;
  // The digest of the camera.
  Digested digest;
};

// What the check keeps of a texture: what names it whatever its id, and its
// digest.
struct TextureRecord {
  // The absolute path of its file.
  std::string file;
  // The color space of its texels, by its OpenColorIO name.
  std::string color_space;
  // The digest of the texture.
  Digested digest;
};

// The prims of each kind the check holds, by id.
using Prototypes =
    memory::IdTable<PrototypeRecord, contract::prim::PrototypeId>;
using Lights = memory::IdTable<LightRecord, contract::prim::LightId>;
using Materials = memory::IdTable<MaterialRecord, contract::prim::MaterialId>;
using Cameras = memory::IdTable<CameraRecord, contract::prim::CameraId>;
using Textures = memory::IdTable<TextureRecord, contract::prim::TextureId>;

}  // namespace umbra::device::validation::internal

namespace umbra::device::validation {

// What the check holds of every kind. Each table holds the records of the
// prims of one kind, by id. Each is named as the member of ChangeSet that
// holds the kind's changes. The state is copyable, so that a change set
// applies to a copy.
struct ChangeSetCheck::State {
  internal::Prototypes prototypes;
  internal::Lights lights;
  internal::Materials materials;
  internal::Cameras cameras;
  internal::Textures textures;
};

}  // namespace umbra::device::validation

namespace umbra::device::validation::internal {

// The state, by a shorter name for the helpers below.
using State = ChangeSetCheck::State;

// Applies to `record` the members of `prototype` that `changes` names
// (kPrototypeMemberChanges). It applies their digests, and the sizes and
// materials that the checks read. The rest of the record is kept, as a
// device keeps the rest of its copy.
void Record(const contract::prim::Prototype& prototype,
            contract::prim::ChangeFlags changes, PrototypeRecord& record);

// The record of a light: its path, shape, portals and digest.
LightRecord RecordOf(const contract::prim::Light& light);

// The record of a material: its path and digest.
MaterialRecord RecordOf(const contract::prim::MaterialNetwork& material);

// The record of a camera: its path and digest.
CameraRecord RecordOf(const contract::prim::Camera& camera);

// The record of a texture: its file and color space, copied, and its
// digest.
TextureRecord RecordOf(const contract::prim::Texture& texture);

// A digest of the prims `state` holds, by their paths and texture files,
// whatever their ids. It hashes the entries of each kind in turn, each kind
// sorted by key. Each kind's count is hashed first, so that kinds cannot
// run into each other.
Digest StateDigest(const State& state);

}  // namespace umbra::device::validation::internal

UMBRA_ASSUME_NONNULL_END
