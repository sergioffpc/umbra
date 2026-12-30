// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A guiding field, trained by Open PGL from the samples of bounces, and given
// back as plain bytes. This file owns what path guiding is and how a field
// learns. What a field is, its regions and its lobes, and how a bounce reads
// it, belong to include/umbra/render/backend/guiding/guiding_field.h.
//
// The problem. A path tracer follows a path of light backward, from the camera
// into the scene. At each bounce it picks the next direction from the material
// alone. In a room lit through a small window, few of those directions find the
// window, and the image is grainy.
//
// The solution. Path guiding learns, from the paths already traced, from which
// directions light reaches each part of the scene. Later bounces then go those
// ways more often. The image converges to the same result, with less noise.
//
// The field. What path guiding learns is the guiding field. It splits the box
// of the scene into regions, and each region holds a few lobes, bumps of the
// directions that light comes from. For a point and a direction, the field
// gives a density per steradian: how often a bounce from the point goes that
// way.
//
// Samples. The field learns from samples. Each says, of one bounce, where it
// was, which way it went, how much light came back from there, how likely that
// direction was, and how far away the light was. The distance lets Open PGL
// turn a lobe toward the light as the point moves inside its region.
//
// Training. Field::Train gives Open PGL a set of samples, and Open PGL fits the
// tree and the lobes to them. A second set refines the field that the first
// made. Open PGL trains in its deterministic mode: it sorts the samples first.
// The same samples then give a field that answers the same, whatever their
// order and the number of threads. The training runs on oneTBB, the thread pool
// of the process (docs/adr/0001-onetbb-thread-pool.md), in the caller's arena.
//
// The bytes. Field::Export copies the field into one buffer without pointers,
// so that it can cross the network and be copied into each device's memory.
// The layout is that of Open PGL's openpgl/surfacefieldexport.h: a header, then
// the tree's nodes, the regions, each region's neighbours and the lobes. Their
// order may differ from one training to the next, so two fields are compared by
// their answers, and not by their bytes. Open PGL's training also depends on
// the width of its vector instructions. So the bridge always trains eight
// lanes wide: AVX2 on amd64, and pairs of NEON registers on arm64, whose own
// registers are four lanes wide. The render backend
// reads and checks the bytes
// (include/umbra/render/backend/guiding/field_arrays.h).

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/direction.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::openpgl {

// Open PGL's own reading of a trained field (distribution.h).
class Distribution;

// What one bounce of a path saw: the light that reached a point of a surface
// from one direction. Every number is finite, but the distance.
struct Sample {
  // The point of the surface where the bounce was.
  math::Pointf<math::World> position;
  // The direction the bounce went in, toward where the light came from.
  math::Directionf<math::World> direction;
  // The light that came back along `direction`: its radiance
  // (include/umbra/render/frontend/delegate/light.h), one number for all
  // wavelengths. At least 0.
  float light = 0;
  // The density per steradian of `direction`, as the bounce drew it. Above
  // 0.
  float density = 0;
  // How far the light was from `position`: to the next surface, or infinity
  // for light from no surface, such as a dome's. Train hands Open PGL 1e6 m
  // for infinity, as Open PGL's own path storage does for the light of an
  // environment. Above 0.
  quantity::Meters<float> distance{0};
};

// The limit on κ, the width of a lobe, that Create hands each field's
// configuration: Open PGL's default, PGL_VMM_MAX_KAPPA. A lobe of this κ holds
// most of its light within about a tenth of a degree of its mean. Open PGL does
// not write this κ itself: kLargestKappa is the one it writes.
inline constexpr float kKappaLimit = 320'000;

// The largest κ that Open PGL writes in a field trained under kKappaLimit:
// 322,638.78, the κ of its narrowest lobes.
//
// Open PGL keeps a lobe's width as a float, the mean cosine of the lobe's
// directions, and turns it into κ when it writes the lobe. It stops the mean
// cosine at the one of kKappaLimit, so the narrowest lobes have the κ of that
// float mean cosine, which is not kKappaLimit itself. Both steps use Open PGL's
// formulas, in floats:
//
// 1. The mean cosine of κ is 1 / tanh(κ) − 1 / κ. tanh(κ) is 1 as a float for
//    any κ above 10, so the mean cosine of kKappaLimit is the float nearest
//    1 − 1 / 320,000.
// 2. The κ of a mean cosine m is (3m − m³) / (1 − m²). The floats near 1 lie
//    6 parts in 100 million apart, and 1 − m² is about 6 parts in a million,
//    so the step of one float moves κ by about 2%. Rounded to its float, the
//    mean cosine of step 1 lies a little nearer 1 than the exact one, and its κ
//    is 0.8% above kKappaLimit.
//
// A test of the render backend trains a field toward a point light through
// this bridge, and checks that its narrowest lobes hold exactly this κ.
inline constexpr float kLargestKappa = [] {
  static_assert(kKappaLimit > 10, "tanh of the limit is 1 as a float");
  const float mean_cosine = 1.0F - (1.0F / kKappaLimit);
  const float squared = mean_cosine * mean_cosine;
  return ((3.0F * mean_cosine) - (mean_cosine * squared)) / (1.0F - squared);
}();

// Is the tag of the regions of a field.
struct FieldRegion {
  using Rep = std::uint32_t;
};

// How many regions a field holds.
using RegionCount = quantity::Count<FieldRegion>;

// The regions of the field whose export is `exported` (Field::Export), as its
// header says. 0 when the bytes are too few to hold a header.
[[nodiscard]] RegionCount RegionsOf(std::span<const std::byte> exported);

// A guiding field that Open PGL trains, released when it is destroyed. One call
// at a time may use it.
class UMBRA_OWNER Field {
 public:
  // Creates a field of the scene inside `bounds`, which has learned nothing
  // yet. Open PGL enlarges the box a little. The field has no answer outside
  // it. Fails with kInvalidArgument when a corner of `bounds` is not finite,
  // or when its least corner lies above its greatest on some axis.
  [[nodiscard]] static std::expected<Field, core::Error> Create(
      const math::Boxf<math::World>& bounds);

  // Trains the field from `samples`, which may lie a little outside the
  // bounds, by rounding. The first call fits the field to them. Each later
  // call refines it. Fails with kInvalidArgument, and leaves the field as it
  // was, when there is no sample, when a sample breaks a rule of Sample,
  // naming the first such sample, or when no sample carries light. Fails with
  // kResourceExhausted when Open PGL fails during the training, as when memory
  // runs out. The field then holds nothing that can be read, and every later
  // call fails with kFailedPrecondition.
  [[nodiscard]] std::expected<void, core::Error> Train(
      std::span<const Sample> samples);

  // The field, as bytes in the layout of Open PGL's
  // openpgl/surfacefieldexport.h (see the file's description). The bytes start
  // where operator new aligns them, at 16 bytes, more than the 8 their numbers
  // need. Two exports of a field are equal, byte for byte. Fails with
  // kFailedPrecondition when the field has learned nothing, or when a training
  // failed.
  [[nodiscard]] std::expected<std::vector<std::byte>, core::Error> Export()
      const;

 private:
  // A distribution reads Open PGL's field, once it has learned.
  friend class Distribution;

  // How far the field has learned.
  enum class State : std::uint8_t {
    // No training has succeeded: there is nothing to read.
    kUntrained,
    // A training has succeeded: the field can be read.
    kTrained,
    // A training failed inside Open PGL: what the field holds is unknown.
    kBroken,
  };

  // Releases `field`, Open PGL's.
  static void Release(void* field);

  // Owns `field`, a field Open PGL created, which has learned nothing.
  explicit Field(void* field) : handle_(field) {}

  // Open PGL's field, whose type only the bridge's sources see.
  core::HandleOwner<void * UMBRA_NULLABLE, &Field::Release> handle_;
  // How far the field has learned.
  State state_ = State::kUntrained;
};

}  // namespace umbra::base::bridge::openpgl

UMBRA_ASSUME_NONNULL_END
