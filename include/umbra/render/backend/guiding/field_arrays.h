// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The arrays of a guiding field, read from the bytes that Open PGL exports and
// checked once, before any device reads them. What a guiding field is belongs
// to include/umbra/render/backend/guiding/guiding_field.h.
//
// The problem. The bytes of a field come from another machine, over the
// network. A device reads them on the hot path, where nothing may check them
// again (docs/adr/0003-no-allocations-on-the-hot-path.md). A wrong index there
// would read memory outside the arrays, and a tree whose nodes lead back up
// would never end.
//
// The solution. Read checks every number that the reader relies on, and
// copies the bytes into typed arrays. It refuses the whole field at the first
// number that breaks a rule, and names it. A device then reads the arrays, or
// copies of them in its own memory, through a GuidingField. The rules:
//
// - The header fits, says the size of the bytes, and places each array inside
//   them, after the header and before the next array.
// - The box is finite and not inside out. The field reads the region of the
//   point, or one of the nearest; it turns its lobes or keeps them.
// - The tree has at least one node. A node that cuts has a finite position,
//   and both its children lie after it in the array, so every walk down the
//   tree ends. A leaf names a region of the array.
// - A region's pivot is finite. Its lobes and neighbours lie in their arrays.
//   It holds at most 32 lobes, and lists at most 8 neighbours, and at least
//   one when the field reads the nearest regions. Its lobes' weights add up to
//   1, within kWeightTolerance.
// - A neighbour's position is finite, and its region lies in the array.
// - A lobe's mean has length 1. Its weight lies in [0, 1]. Its κ is at least
//   0, and at most the largest κ that the field was trained with, which the
//   caller gives, within kKappaTolerance. Its peak and its e^(−2κ) are those
//   that its κ gives, within kLobeTolerance, so that its densities add up to 1
//   and its draws follow them. Its distance is 0 or more, and may be infinite:
//   0 is a distance that Open PGL has not learned, and an infinite one a light
//   far away. Neither turns the lobe.
//
// Open PGL's third way to choose a region, among all the neighbours by their
// distances, is refused: Open PGL v0.7.1 itself reads it wrongly in fields of
// fewer than 8 regions, and umbra trains no field that uses it.

#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/math/box.h"
#include "umbra/base/math/spaces.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/guiding_field.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding {

// How far from 1 the weights of a region's lobes may add up to. Open PGL
// keeps them as floats that add up to 1 but for rounding, a few parts in 10
// million for 32 lobes.
inline constexpr double kWeightTolerance = 1e-4;

// How far, as a share, a lobe's peak and its e^(−2κ) may lie from those that
// its κ gives. Open PGL computes them in floats, a few parts in 10 million
// from the exact values.
inline constexpr double kLobeTolerance = 1e-4;

// How far, as a share, a lobe's κ may lie above the largest κ that the field
// was trained with. Open PGL keeps a lobe's width as a float mean cosine, and
// near its largest κ one float more moves κ by about 2%
// (include/umbra/base/bridge/openpgl/field.h). The κ it writes where it stops
// is 0.8% above the largest; 10% leaves room for a few floats of rounding more.
inline constexpr double kKappaTolerance = 0.1;

// The checked arrays of a guiding field, which a GuidingField views. Only Read
// makes them.
class FieldArrays {
 public:
  // The arrays of the field in `bytes`, in the layout of Open PGL's
  // openpgl/surfacefieldexport.h, trained with lobes of κ up to `max_kappa`:
  // the Open PGL bridge's kMaxKappa. Fails with kInvalidArgument, naming the
  // first number that breaks a rule of the file's description.
  [[nodiscard]] static std::expected<FieldArrays, base::core::Error> Read(
      std::span<const std::byte> bytes, float max_kappa);

  // The view of the arrays, which they outlive.
  [[nodiscard]] GuidingField View() const UMBRA_LIFETIMEBOUND;

 private:
  // No arrays yet: Read fills them.
  FieldArrays() = default;

  // See GuidingField::bounds.
  base::math::Boxf<base::math::World> bounds_;
  // See GuidingField::nodes.
  std::vector<Node> nodes_;
  // See GuidingField::regions.
  std::vector<Region> regions_;
  // See GuidingField::neighbours.
  std::vector<Neighbour> neighbours_;
  // See GuidingField::lobes.
  std::vector<Lobe> lobes_;
  // See GuidingField::lookup.
  Lookup lookup_ = Lookup::kRegion;
  // See GuidingField::parallax.
  Parallax parallax_ = Parallax::kFixed;
};

}  // namespace umbra::render::backend::guiding

UMBRA_ASSUME_NONNULL_END
