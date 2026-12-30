// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A device's estimate of what a frame would take in its memory, by prim and by
// kind, made without a commit
// (docs/adr/0101-the-memory-a-scene-takes-is-checked-by-a-command-of-its-own-which-syncs-the-frame.md).
// This file owns what the estimate holds.
//
// The problem. A device counts the bytes it holds only after a commit
// (include/umbra/contract/metric/commit_figures.h). A frame that does not fit
// a GPU is then found only once the run has loaded the scene, and the figures
// say which kinds of memory are full, but not which prims fill them.
//
// The solution. A device reads the frame's change set, as the commit would get
// it, and the frame's render products. It works out what it would hold, and
// holds nothing of it. For each prim it gives a range of bytes for each kind
// of memory (include/umbra/contract/metric/byte_range.h). The bytes that belong
// to no prim, such as the device film and the paths, come apart, by kind. A
// device that knows its memory gives its capacity too.
//
// For example, a scene of a car and a tree, with one texture that both of
// their materials read, gives five prims:
//
//   prim                          points       structures        users
//   /World/Car                    48 MiB       30 to 70 MiB
//   /World/Tree                   12 MiB       8 to 18 MiB
//   /World/Looks/Paint            -            -                 /World/Car
//   /World/Looks/Bark             -            -                 /World/Tree
//   /show/tex/scratches.exr       -            -                 Paint, Bark
//   no prim: films 32 MiB, paths 9 MiB
//
// Shared prims. A prim that others refer to is listed once, with the prims
// that refer to it: a material with the prototypes that bind it, a texture
// with the materials and the lights that read it, and a portal with the domes
// that it lights. A prototype that the scene shows in many places is one prim
// with the count of its instances. The bytes of each prim count once, so the
// prims and the bytes of no prim sum to the device's whole estimate.

#pragma once

#include <expected>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/byte_range.h"
#include "umbra/contract/metric/frame_counts.h"
#include "umbra/contract/prim/change_set.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::pipeline {

// A prim of a change set: its kind, by the type of its id, and its id.
using PrimKey =
    std::variant<contract::prim::PrototypeId, contract::prim::LightId,
                 contract::prim::MaterialId, contract::prim::CameraId,
                 contract::prim::TextureId>;

// What one prim would take in a device's memory.
struct PrimEstimate {
  // The prim.
  PrimKey prim;
  // The path of its prim in the stage ("/World/Car/Body"). A texture has no
  // prim of its own, so it has the path of its file.
  std::string path;
  // Its bytes, by kind. A kind it takes nothing of is 0 to 0.
  contract::metric::RangeByKind bytes;
  // The prims that refer to it, each once, in the order of the change set:
  // - of a material, the prototypes that bind it;
  // - of a texture, the materials and the lights that read it;
  // - of a light, the domes it is a portal of.
  // It is empty for a prim that no other refers to.
  std::vector<PrimKey> users;
  // The places in which the scene shows it: the instances of a prototype or
  // of a light. It is 0 for the other kinds.
  contract::prim::InstanceCount instances;
  // The triangles of a prototype, as the change set holds them, after
  // dicing. None for the other kinds.
  std::optional<contract::metric::TriangleCount> triangles;
};

// What a frame would take in a device's memory (see the top of this file).
struct MemoryEstimate {
  // Each prim the change set adds, once: the prototypes, then the lights,
  // the materials, the cameras and the textures, each kind in the order of
  // the change set.
  std::vector<PrimEstimate> prims;
  // The bytes that belong to no prim, by kind: the device film and the
  // tables it is sampled with, the paths, and the tables that the device
  // derives from all the prims at once, such as the lights a path chooses
  // from.
  contract::metric::RangeByKind unowned;
  // The bytes of memory the device has, or none when it does not know them.
  std::optional<base::quantity::Bytes> capacity;

  // The bytes of every prim and of no prim, by kind.
  [[nodiscard]] contract::metric::RangeByKind ByKind() const;
};

// Lists the prims that `changes` adds, as MemoryEstimate::prims holds them,
// with their paths, their users, their instances and the triangles of each
// prototype, and no bytes. A device
// fills in their bytes. `changes` is a frame's whole change set, as a device
// that holds nothing would commit it: it adds every prim. Fails with
// kInvalidArgument when it updates or removes one, or when an id is not
// below its kind's count.
[[nodiscard]] std::expected<MemoryEstimate, base::core::Error> ListPrims(
    const contract::prim::ChangeSet& changes);

}  // namespace umbra::device::pipeline

UMBRA_ASSUME_NONNULL_END
