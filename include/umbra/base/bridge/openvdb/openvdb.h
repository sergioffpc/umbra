// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenVDB, the library that stores volumes. The bridge only
// initializes the library. Nothing in umbra reads a volume.
//
// OpenVDB stores a volume, such as a density or a temperature, as a sparse
// grid of voxels. The grid is a shallow tree. In OpenVDB's standard
// configuration, each leaf is a block of 8 × 8 × 8 voxels. The tree keeps a
// leaf only where the volume has values. A cloud then costs memory in
// proportion to where it is, rather than to its bounds.
//
// Sources:
// - Ken Museth, "VDB: High-Resolution Sparse Volumes with Dynamic
//   Topology", ACM Transactions on Graphics 32(3), 2013,
//   doi:10.1145/2487228.2487235. It gives the VDB tree of grids that
//   OpenVDB implements.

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
