// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OpenVDB bridge sets the library up.
// include/umbra/base/bridge/openvdb/openvdb.h says what a sparse volume is.
//
// 1. Call OpenVDB's initialize. It registers the types of grid, metadata and
//    transform that a file may hold, so that OpenVDB can read them. Turn what
//    it throws into an error.
// 2. Log the library's version.

#include "umbra/base/bridge/openvdb/openvdb.h"

#include <openvdb/openvdb.h>
#include <openvdb/version.h>

#include <exception>
#include <expected>
#include <format>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::openvdb {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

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

}  // namespace umbra::base::bridge::openvdb
