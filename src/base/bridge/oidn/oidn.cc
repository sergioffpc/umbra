// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How Open Image Denoise is initialized for the process. Initialize logs
// OIDN's version at debug, from the headers umbra was built with. OIDN
// needs no global setup. umbra::coordinator::image creates each OIDN device on
// demand.

#include "umbra/base/bridge/oidn/oidn.h"

#include <OpenImageDenoise/config.h>

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::oidn {

std::expected<void, core::Error> Initialize() {
  UMBRA_LOG_DEBUG(kOidn, "Open Image Denoise {}", OIDN_VERSION_STRING);
  return {};
}

}  // namespace umbra::base::bridge::oidn
