// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What the change set check holds from the change sets before: a record of
// each prim, by id in a table per kind.
//
// The check keeps no value of a prim, only a record of it: its path, the
// sizes a later partial update is checked against, the ids it refers to
// that its checks need, and a 64-bit FNV-1a digest of it, one per member
// for a prototype, whose updates replace some of its members.
//
// The digest of the state hashes each prim under its path (a texture under
// its file and color space), with the ids it kept resolved to the paths of
// the prims they name, and sorts the prims by path first: the ids, which
// the render delegate assigns and reuses as it sees fit, never reach it.

#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "check_digest.h"
#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/change_set_check.h"
#include "umbra/device/id_table.h"
#include "umbra/device/members.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::internal {

// What the check keeps of a prototype: its path, the sizes its updates are
// checked against, its materials, and a digest of each of its members.
struct PrototypeRecord {
  // Its prim's path, which an update must repeat.
  std::string path;
  // The points of each motion sample, which an update of its points alone
  // must keep, and its per-vertex primvars must count.
  std::size_t points = 0;
  // Its source faces, which its per-face primvars must count.
  std::size_t faces = 0;
  // Its triangles, which its per-corner primvars and triangle materials
  // must count.
  std::size_t triangles = 0;
  // The ids of its materials, its own first, which must stay held.
  std::vector<MaterialId> materials;
  // The digest of each of its members, in the order of Prototype's member
  // list: an update replaces those its flags name
  // (kPrototypeMemberChanges).
  std::array<Digested, kMemberCount<Prototype>> members{};
};

// What the check keeps of a light: its path, the index of its shape, a
// dome's portals, and its digest.
struct LightRecord {
  // Its prim's path.
  std::string path;
  // The index of its shape's alternative in Light::Shape, which tells a
  // portal from the other shapes.
  std::size_t shape = 0;
  // The portals of a dome light, by id; empty for every other light.
  std::vector<LightId> portals;
  // The digest of the light.
  Digested digest;
};

// The index of a portal in Light::Shape: what a dome's portal must hold.
constexpr std::size_t kPortalShape =
    Light::Shape(std::in_place_type<Light::Portal>).index();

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

// What the check keeps of a texture: what names it whatever its id, and
// its digest.
struct TextureRecord {
  // The absolute path of its file.
  std::string file;
  // The color space of its texels, by its OpenColorIO name.
  std::string color_space;
  // The digest of the texture.
  Digested digest;
};

// The prims of each kind the check holds, by id.
using Prototypes = IdTable<PrototypeRecord, PrototypeId>;
using Lights = IdTable<LightRecord, LightId>;
using Materials = IdTable<MaterialRecord, MaterialId>;
using Cameras = IdTable<CameraRecord, CameraId>;
using Textures = IdTable<TextureRecord, TextureId>;

}  // namespace umbra::device::internal

namespace umbra::device {

// What the check holds of every kind: one table per kind, each named as
// the member of ChangeSet that holds the kind's changes, of the records of
// the prims held, by id. Copyable, so that a change set applies to a copy.
struct ChangeSetCheck::State {
  internal::Prototypes prototypes;
  internal::Lights lights;
  internal::Materials materials;
  internal::Cameras cameras;
  internal::Textures textures;
};

}  // namespace umbra::device

namespace umbra::device::internal {

// The state, by a shorter name for the helpers below.
using State = ChangeSetCheck::State;

// Applies to `record` the members of `prototype` that `changes` names
// (kPrototypeMemberChanges): their digests, and the sizes and materials its
// checks read; the rest of the record is kept, as a device keeps the rest
// of its copy.
void Record(const Prototype& prototype, ChangeFlags changes,
            PrototypeRecord& record);

// The record of a light: its path, shape, portals and digest.
LightRecord RecordOf(const Light& light);

// The record of a material: its path and digest.
MaterialRecord RecordOf(const MaterialNetwork& material);

// The record of a camera: its path and digest.
CameraRecord RecordOf(const Camera& camera);

// The record of a texture: its file and color space, copied, and its
// digest.
TextureRecord RecordOf(const Texture& texture);

// A digest of the prims `state` holds, by their paths and texture files,
// whatever their ids: the entries of each kind in turn, each kind sorted by
// key, and each count hashed first so that kinds cannot run into each
// other.
Digest StateDigest(const State& state);

}  // namespace umbra::device::internal

UMBRA_ASSUME_NONNULL_END
