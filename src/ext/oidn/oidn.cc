// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How Open Image Denoise is initialized for the process. Initialize logs
// OIDN's version at debug, from the headers umbra was built with. OIDN
// needs no global setup. umbra::render creates each OIDN device on
// demand.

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
