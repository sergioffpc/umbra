// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenVDB, the library that stores volumes. Nothing in umbra
// reads a volume. The bridge only sets the library up at startup and logs its
// version. Every release then builds, links and starts the library.
//
// What a volume is. A volume fills space, as smoke or a cloud does. At each
// point it has a value, such as a density or a temperature. A computer stores
// the values in a grid of voxels, small cubes that each hold one value. A grid
// of 1000 voxels a side has a billion of them, and most hold nothing but empty
// air.
//
// What OpenVDB does. OpenVDB stores a sparse grid, which leaves the empty parts
// out. It groups the voxels into blocks, of 8 × 8 × 8 voxels in its standard
// configuration. It keeps a block only where the volume has values, and finds
// the blocks through a shallow tree. Seen from the side, a cloud is a few
// blocks of a large grid:
//
//   ┌───┬───┬───┬───┬───┬───┐
//   │   │   │   │   │   │   │
//   ├───┼───┼───┼───┼───┼───┤
//   │   │   │░▒▒│▓▓░│   │   │   the marked blocks are stored,
//   ├───┼───┼───┼───┼───┼───┤   and the empty ones are not
//   │   │░▒▓│███│██▓│▒░ │   │
//   └───┴───┴───┴───┴───┴───┘
//
// So the memory that a cloud takes depends on the cloud, and not on the size of
// the grid around it.
//
// Sources:
// - Ken Museth, "VDB: High-Resolution Sparse Volumes with Dynamic Topology",
//   ACM Transactions on Graphics 32(3), 2013, doi:10.1145/2487228.2487235. It
//   gives the VDB tree of grids that OpenVDB implements.

#pragma once

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::openvdb {

// Initializes OpenVDB for the process. It registers OpenVDB's grid types and
// logs its version at debug. Fails with kUnavailable when OpenVDB throws.
// Call it once at startup, after diagnostic::SetLogSink.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::base::bridge::openvdb

UMBRA_ASSUME_NONNULL_END
