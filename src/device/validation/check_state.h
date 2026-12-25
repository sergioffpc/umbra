// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the change set check remembers from one change set to the next: a record
// of each prim, in a table per kind of prim, by id
// (include/umbra/device/memory/id_table.h).
//
// What a record holds. A record keeps only what the checks of later change sets
// and the digest need:
//
// - the prim's path. An update of a prototype must name the same path;
// - sizes. New points for a mesh of 4 points must be 4 points too, because the
//   triangles it keeps still name them;
// - the ids of the prims that it must not lose, a prototype's materials and a
//   dome light's portals;
// - a digest of its values (src/device/validation/check_digest.h). It comes
//   with the ids of the prims that the values refer to. The ids of the textures
//   that a material or a light must not lose are among them.
//
// A light, a material or a camera has one digest, since an update replaces it
// whole. An update of a prototype replaces only some of its members, and gives
// only those. So a prototype has one digest per member. An update replaces the
// digests of the members it gives, and the others stay.
//
// The digest of all the prims. StateDigest makes one digest of every record. It
// must not depend on the ids, because two renders of one scene may number the
// prims differently. So it names each prim by a key that no id changes: the
// prim's path, or the file and the color space of a texture. It uses the keys
// in two places:
//
// 1. For each id that a prim refers to, it takes the key of the prim that holds
//    the id.
// 2. It takes the prims of each kind in the order of their keys, and not of
//    their ids.
//
// For example, two renders hold the same two cameras, under different ids:
//
//                     by id               by key, as the digest takes them
//   one render        0: /a    1: /b      /a, /b
//   another render    0: /b    1: /a      /a, /b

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

// What the check keeps of a prototype: a triangle mesh with the instances that
// place it (include/umbra/contract/prim/prototype.h).
struct PrototypeRecord {
  // Its prim's path, which an update must repeat.
  std::string path;
  // How many points each motion sample has. An update of the points alone must
  // keep this number. A primvar that gives a value per vertex must have this
  // many values.
  std::size_t points = 0;
  // How many source faces it has, the polygons that its triangles are cut from.
  // A primvar that gives a value per face must have this many values.
  std::size_t faces = 0;
  // How many triangles it has. A primvar that gives a value per corner must
  // have three indices for each. The triangle materials, when given, must be
  // one for each.
  std::size_t triangles = 0;
  // The ids of its materials, its own first. Each must stay held for as long as
  // the prototype is.
  std::vector<contract::prim::MaterialId> materials;
  // The digest of each of its members, in the order of Prototype's member
  // list. An update replaces the digests of the members that its flags name.
  // kPrototypeMemberChanges says which flags name each member.
  std::array<Digested, contract::prim::kMemberCount<contract::prim::Prototype>>
      members{};
};

// What the check keeps of a light (include/umbra/contract/prim/light.h).
struct LightRecord {
  // Its prim's path.
  std::string path;
  // Which shape it has, as an index into the variant Light::Shape. It tells a
  // portal from the other shapes.
  std::size_t shape = 0;
  // The ids of the portals of a dome light: the openings, such as windows, that
  // its light comes in through. It is empty for every other light.
  std::vector<contract::prim::LightId> portals;
  // The digest of the light.
  Digested digest;
};

// The index of a portal in Light::Shape: the shape of every light that a dome
// light names as its portal.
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

// What the check keeps of a texture. A texture has no path in the scene. Its
// file and its color space together name it.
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

// The record of every prim held: a table per kind, by id. Each table has the
// name of the member of ChangeSet that holds the changes of its kind. The state
// can be copied, so that a change set is applied to a copy first.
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

// Records in `record` the members of `prototype` that `changes` names: their
// digests, and the sizes and materials that the checks read. The rest of the
// record stays, as the rest of a device's copy does.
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

// The digest of every prim that `state` holds, whatever their ids. See the top
// of this file.
Digest StateDigest(const State& state);

}  // namespace umbra::device::validation::internal

UMBRA_ASSUME_NONNULL_END
