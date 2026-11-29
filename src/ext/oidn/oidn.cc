// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How Open Image Denoise is initialized for the process.
//
// 1. Its version, from the headers it was built with, is logged at debug.
//    OIDN needs no global setup: each device is created on demand.

#include "umbra/ext/oidn/oidn.h"

#include <OpenImageDenoise/config.h>

#include <expected>

#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::ext::oidn {

std::expected<void, core::Error> Initialize() {
  UMBRA_LOG_DEBUG(kOidn, "Open Image Denoise {}", OIDN_VERSION_STRING);
  return {};
}

}  // namespace umbra::ext::oidn
