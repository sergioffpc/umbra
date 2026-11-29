// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OpenVDB bridge: the library's initialization. Sparse volumes are
// summarised in include/umbra/ext/openvdb/openvdb.h.
//
// How OpenVDB is initialized:
//   1. Call openvdb::initialize, which registers the grid, metadata and
//      transform types files are read with, and turn what it throws into
//      an error.
//   2. Log the library's version.

#include "umbra/ext/openvdb/openvdb.h"

#include <openvdb/openvdb.h>
#include <openvdb/version.h>

#include <exception>
#include <expected>
#include <format>

#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::ext::openvdb {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

std::expected<void, Error> Initialize() {
  try {
    ::openvdb::initialize();
  } catch (const std::exception& error) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("OpenVDB: cannot initialize: {}", error.what())));
  }
  UMBRA_LOG_DEBUG(kVdb, "OpenVDB {}",
                  ::openvdb::OPENVDB_VERSION_NAME::getLibraryVersionString());
  return {};
}

}  // namespace umbra::ext::openvdb
