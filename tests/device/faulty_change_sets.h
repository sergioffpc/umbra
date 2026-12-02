// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Change sets whose ids do not apply to a device that holds nothing, one per
// rule of include/umbra/device/id_table.h they break, each with the error
// message the CPU and GPU devices fail their commit with. The tests of the CPU
// device (tests/device/id_fault_test.cc) and of the GPU device
// (tests/device/gpu/id_fault_test.cc) commit each to a fresh device: the
// messages are written out here, apart from the code that words them, so
// that a device that words a fault otherwise, or applies no ids of a kind,
// fails both.

#ifndef UMBRA_TESTS_DEVICE_FAULTY_CHANGE_SETS_H_
#define UMBRA_TESTS_DEVICE_FAULTY_CHANGE_SETS_H_

#include <array>
#include <string_view>

#include "umbra/core/safety.h"
#include "umbra/device/change_set.h"
#include "umbra/device/render_data.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::testing {

// A change set that a device holding nothing fails to commit, and why.
struct FaultyChangeSet {
  // What is wrong with it, as the test's trace names the case.
  std::string_view name;
  // The change set; its views point into the arrays below.
  ChangeSet changes;
  // The message of the error the CPU and GPU devices fail the commit with.
  std::string_view message;
};

// Prototype 0, twice.
inline const std::array<Prototype, 2> kTwoPrototypes = [] {
  std::array<Prototype, 2> prototypes;
  for (Prototype& prototype : prototypes) {
    prototype.id = PrototypeId{0};
  }
  return prototypes;
}();
// Light 0, which no device holds.
inline const std::array<Light, 1> kLight = [] {
  std::array<Light, 1> lights;
  lights.front().id = LightId{0};
  return lights;
}();
// Material 1, past the one material id.
inline const std::array<MaterialNetwork, 1> kMaterial = [] {
  std::array<MaterialNetwork, 1> materials;
  materials.front().id = MaterialId{1};
  return materials;
}();
// Texture 0, which no device holds.
inline const std::array kTexture = {TextureId{0}};

// Every case, in the order of the kinds a device applies the ids of.
inline const std::array<FaultyChangeSet, 4> kFaultyChangeSets = [] {
  std::array<FaultyChangeSet, 4> cases;
  cases.at(0).name = "a prototype added twice";
  cases.at(0).changes.ids.prototypes = 1;
  cases.at(0).changes.prototypes.added = kTwoPrototypes;
  cases.at(0).message = "prototype 0 is added, but already held";
  cases.at(1).name = "a light updated and not held";
  cases.at(1).changes.ids.lights = 1;
  cases.at(1).changes.lights.updated = kLight;
  cases.at(1).message = "light 0 is updated, but not held";
  cases.at(2).name = "a material past the material ids";
  cases.at(2).changes.ids.materials = 1;
  cases.at(2).changes.materials.added = kMaterial;
  cases.at(2).message = "material 1 is not below the number of ids of its kind";
  cases.at(3).name = "a texture removed and not held";
  cases.at(3).changes.ids.textures = 1;
  cases.at(3).changes.textures.removed = kTexture;
  cases.at(3).message = "texture 0 is removed, but not held";
  return cases;
}();

}  // namespace umbra::device::testing

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_TESTS_DEVICE_FAULTY_CHANGE_SETS_H_
