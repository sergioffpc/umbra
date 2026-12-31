// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Four change sets that are wrong for a device that holds nothing yet. Each has
// an id that breaks one rule of include/umbra/device/memory/id_table.h. Each
// comes with the message that the CPU and GPU devices fail with.
//
// Three tests use them. The tests of the CPU device
// (tests/device/cpu/id_fault_test.cc) and of the GPU device
// (tests/device/gpu/id_fault_test.cc) commit each to a fresh device, and
// compare the whole message. The test of the change set check
// (tests/device/validation/change_set_check_test.cc) gives each to a fresh
// check. The check has messages of its own, so that test compares only the prim
// that the message names.
//
// The messages are written out here, apart from the code that builds them. So a
// device that puts a fault in other words fails its test, and so does a device
// that skips the ids of one kind of prim.

#pragma once

#include <array>
#include <string_view>

#include "umbra/base/core/safety.h"
#include "umbra/shared/prim/change_set.h"
#include "umbra/shared/prim/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::validation::testing {

// A change set that a device holding nothing fails to commit, and why.
struct FaultyChangeSet {
  // What is wrong with the change set, as the test's trace names the case.
  std::string_view name;
  // The change set. Its views point into the arrays below.
  shared::prim::ChangeSet changes;
  // The message of the error the CPU and GPU devices fail the commit with.
  std::string_view message;
};

// Prototype 0, twice.
inline const std::array<shared::prim::Prototype, 2> kTwoPrototypes = [] {
  std::array<shared::prim::Prototype, 2> prototypes;
  for (shared::prim::Prototype& prototype : prototypes) {
    prototype.id = shared::prim::PrototypeId{0};
  }
  return prototypes;
}();
// Light 0, which no device holds.
inline const std::array<shared::prim::Light, 1> kLight = [] {
  std::array<shared::prim::Light, 1> lights;
  lights.front().id = shared::prim::LightId{0};
  return lights;
}();
// Material 1. Its change set says that there is one material id, which is 0.
inline const std::array<shared::prim::MaterialNetwork, 1> kMaterial = [] {
  std::array<shared::prim::MaterialNetwork, 1> materials;
  materials.front().id = shared::prim::MaterialId{1};
  return materials;
}();
// Texture 0, which no device holds.
inline const std::array kTexture = {shared::prim::TextureId{0}};

// Every case, in the order in which a device applies the ids of the kinds.
inline const std::array<FaultyChangeSet, 4> kFaultyChangeSets = [] {
  std::array<FaultyChangeSet, 4> cases;
  cases.at(0).name = "a prototype added twice";
  cases.at(0).changes.ids.prototypes =
      shared::prim::IdCount<shared::prim::PrototypeId>(1);
  cases.at(0).changes.prototypes.added = kTwoPrototypes;
  cases.at(0).message = "prototype 0 is added, but already held";
  cases.at(1).name = "a light updated and not held";
  cases.at(1).changes.ids.lights =
      shared::prim::IdCount<shared::prim::LightId>(1);
  cases.at(1).changes.lights.updated = kLight;
  cases.at(1).message = "light 0 is updated, but not held";
  cases.at(2).name = "a material past the material ids";
  cases.at(2).changes.ids.materials =
      shared::prim::IdCount<shared::prim::MaterialId>(1);
  cases.at(2).changes.materials.added = kMaterial;
  cases.at(2).message = "material 1 is not below the number of ids of its kind";
  cases.at(3).name = "a texture removed and not held";
  cases.at(3).changes.ids.textures =
      shared::prim::IdCount<shared::prim::TextureId>(1);
  cases.at(3).changes.textures.removed = kTexture;
  cases.at(3).message = "texture 0 is removed, but not held";
  return cases;
}();

}  // namespace umbra::device::validation::testing

UMBRA_ASSUME_NONNULL_END
