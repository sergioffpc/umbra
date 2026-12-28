// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The elements of a guiding field's bytes, as Open PGL writes them
// (openpgl/surfacefieldexport.h): structs of plain numbers, in Open PGL's
// order, without padding. FieldArrays copies each element of the bytes into
// one of these, checks it, and only then makes it an element of umbra's
// (src/render/backend/guiding/field_arrays.cc).
//
// The render backend may not include Open PGL's header, which a bridge owns
// (forge/modules.py). So these copy its layout by hand, and the reader's
// tests check every size, place and number of them against Open PGL's own
// structs (tests/render/backend/guiding/field_arrays_test.cc). A change of
// Open PGL's layout then fails the build of the tests.

#pragma once

#include <array>
#include <cstdint>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::guiding::guiding_internal {

// Open PGL's PGLSurfaceFieldHeader.
struct RawHeader {
  std::uint64_t size;
  std::uint64_t nodes_offset;
  std::uint64_t regions_offset;
  std::uint64_t neighbours_offset;
  std::uint64_t lobes_offset;
  std::uint32_t node_count;
  std::uint32_t region_count;
  std::uint32_t neighbour_count;
  std::uint32_t lobe_count;
  std::uint32_t lookup;
  std::uint32_t parallax;
  std::array<float, 3> lower;
  std::array<float, 3> upper;
};

// Open PGL's PGLSurfaceFieldNode.
struct RawNode {
  float split;
  std::uint32_t bits;
};

// Open PGL's PGLSurfaceFieldRegion.
struct RawRegion {
  std::array<float, 3> pivot;
  std::uint32_t first_lobe;
  std::uint32_t lobe_count;
  std::uint32_t first_neighbour;
  std::uint32_t neighbour_count;
};

// Open PGL's PGLSurfaceFieldNeighbour.
struct RawNeighbour {
  std::array<float, 3> position;
  std::uint32_t region;
};

// Open PGL's PGLSurfaceFieldLobe.
struct RawLobe {
  std::array<float, 3> direction;
  float weight;
  float kappa;
  float normalization;
  float e_minus_2_kappa;
  float distance;
};

}  // namespace umbra::render::backend::guiding::guiding_internal

UMBRA_ASSUME_NONNULL_END
