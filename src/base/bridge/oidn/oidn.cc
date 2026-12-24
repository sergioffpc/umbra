// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How Open Image Denoise is set up for the process. OIDN needs no setup of its
// own, so Initialize only logs OIDN's version at debug, from the headers umbra
// was built with. umbra::coordinator::image creates each OIDN device when it
// needs one.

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
