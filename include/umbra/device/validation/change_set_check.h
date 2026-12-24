// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The change set check: it finds a mistake in what the devices are told to
// render, before any device acts on it. This file owns what the check looks for
// and when it runs.
//
// The problem. A device keeps its own copy of every prim of the scene: each
// mesh, light, material, camera and texture. When the scene changes, the render
// delegate does not send the whole scene again. It sends a change set, which
// lists only the prims added, updated and removed
// (include/umbra/contract/prim/change_set.h). A change set names a prim by an
// id, a small number that a new prim may take once the old one is gone.
//
// So each change set is right only if it fits the ones before it. For example,
// a car reads its paint from material 3. A change set removes material 3, and
// by mistake leaves the car as it is. Later, a new material for the road takes
// the free id 3. The car now reads the material of the road. No function
// fails, and the image is wrong.
//
// The solution. The check follows the change sets as a device does. It keeps a
// short record of each prim that they gave, and compares each new change set
// with that record. In the example, the check knows that the car reads material
// 3. The change set that removes the material fails, with a message that names
// the car, by its path in the scene, and material 3. The render stops there.
//
// When it runs. The check reads every value of each prim that a change set
// gives, which takes time. So it runs only when the device component logs at
// debug level. The ledger looks at that level once, as it is made, and makes
// the check with it (include/umbra/render/frontend/commit/ledger.h). The
// committer then runs the check on each change set, before any device commits
// that change set (src/render/frontend/commit/commit.cc).
//
// Comparing two renders. After each change set, the check logs a digest of all
// that it holds: a number of 64 bits, computed from the prims and their values.
// Equal scenes give equal digests, and different scenes almost never do. So a
// developer can compare two renders by one number each. For example, one render
// loads a scene whole, and another reaches the same scene by many small
// updates. Their digests are equal if the updates left nothing out.
//
// The same prim may have the id 3 in one render, and 5 in the other, because
// the render delegate gives out ids in an order of its own. So the digest names
// a prim by its path, or by its file for a texture, and never by its id.
// src/device/validation/check_digest.h explains how a digest is computed, and
// src/device/validation/check_state.h how the ids are left out.

#pragma once

#include <cstdint>
#include <expected>
#include <memory>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/index.h"
#include "umbra/contract/prim/change_set.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation {

// Is the tag of the change sets that a check has checked, those that failed
// included.
struct ChangeSetTag {
  using Rep = std::uint64_t;
};

// The check, with its record of the prims that every device holds once it has
// committed the change sets checked so far. A prim in that record is called
// held. The check never keeps a prim's values, which may be large. It keeps:
//
// - the prim's path, or a texture's file and color space;
// - the sizes that a later update must agree with;
// - the prims that it refers to;
// - a digest of its values.
//
// The check applies each change set to that record. A change set is consistent
// when it keeps these rules:
//
// 1. Ids. Every id is below the number of ids of its kind. An id is added only
//    when no prim holds it. It is updated or removed only when a prim holds it,
//    and updated at most once.
// 2. References. A prim that the change set gives refers only to held prims.
//    Those that the change set adds count as held, and those that it removes do
//    not. The prims that the change set leaves alone must stay right too: a
//    prototype keeps its materials, and a dome light keeps its portals. The
//    check does not look at the textures of the materials and lights left
//    alone.
// 3. Sizes. Every array has as many elements as the prim's other arrays ask,
//    and an index never points past the end of what it indexes. For example, a
//    triangle of a mesh of 4 points names only the points 0 to 3. The arrays of
//    an updated prototype must also agree with the arrays that it keeps.
// 4. Updates. An updated prototype gives only the members that its change flags
//    name (include/umbra/contract/prim/change_set.h).
// 5. Alignment. Every array of numbers starts at an address that is a multiple
//    of kBufferAlignment, where the ray-tracing libraries can read it in place
//    (include/umbra/contract/prim/render_data.h).
//
// The check logs at debug level, as the device component. For each change set,
// it logs the prims updated and removed, and then what it holds, with
// HeldDigest.
class ChangeSetCheck final {
 public:
  // A check that holds no prim, before the first change set.
  ChangeSetCheck();
  ChangeSetCheck(const ChangeSetCheck&) = delete;
  ChangeSetCheck& operator=(const ChangeSetCheck&) = delete;
  ChangeSetCheck(ChangeSetCheck&&) = delete;
  ChangeSetCheck& operator=(ChangeSetCheck&&) = delete;
  ~ChangeSetCheck();

  // Checks `changes` against what the change sets before it gave. When it is
  // consistent, the check holds the prims as `changes` leaves them. Otherwise
  // Check fails with kInternal, and the message names the first rule broken and
  // the prim that breaks it. The check then holds what it held before.
  [[nodiscard]] std::expected<void, base::core::Error> Check(
      const contract::prim::ChangeSet& changes);

  // A digest of all the prims that the check holds, whatever their ids. Two
  // checks that hold the same prims, with the same values, give the same
  // digest. Two that do not almost never give the same one: with 64 bits, there
  // are about 1.8 · 10¹⁹ digests. HeldDigest walks every prim held, so it is
  // not cheap.
  [[nodiscard]] std::uint64_t HeldDigest() const;

  // The record of the prims held: a table per kind of prim, by id. It is
  // public, and defined in src/device/validation/check_state.h, so that the
  // helpers there can name it.
  struct State;

 private:
  // What the check held after the last consistent change set. Check replaces it
  // only once the whole change set has passed.
  std::unique_ptr<State> state_;
  // The number of change sets checked, consistent or not. The log numbers
  // each change set by it, from 1.
  base::quantity::Count<ChangeSetTag> checked_;
};

}  // namespace umbra::device::validation

UMBRA_ASSUME_NONNULL_END
