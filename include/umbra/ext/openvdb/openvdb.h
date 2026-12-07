// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenVDB, which reads umbra's volumes.
//
// OpenVDB stores a volume (a density, a temperature) as a sparse grid of
// voxels: a shallow tree whose leaves are, in its standard configuration,
// blocks of 8 × 8 × 8 voxels, kept
// only where the volume has values, so that a cloud costs memory in
// proportion to where it is rather than to its bounds. The bridge only
// initializes the library; nothing in umbra reads a volume.
//
// Sources:
// - Ken Museth, "VDB: High-Resolution Sparse Volumes with Dynamic
//   Topology", ACM Transactions on Graphics 32(3), 2013,
//   doi:10.1145/2487228.2487235; the VDB tree of grids this layer wraps.

#ifndef UMBRA_EXT_OPENVDB_OPENVDB_H_
#define UMBRA_EXT_OPENVDB_OPENVDB_H_

#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::openvdb {

// Initializes OpenVDB for the process: registers its grid types and logs its
// version at debug. Fails with kUnavailable when OpenVDB throws. Call it once
// at startup, after core::ConfigureLogging.
[[nodiscard]] std::expected<void, core::Error> Initialize();

}  // namespace umbra::ext::openvdb

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_OPENVDB_OPENVDB_H_
