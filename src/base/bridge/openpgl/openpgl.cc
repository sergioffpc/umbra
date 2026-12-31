// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How Open PGL is set up for the process. Open PGL needs no setup of its own,
// so Initialize only logs Open PGL's version at debug, from the headers umbra
// was built with. Each field creates what it needs (field.cc).

#include "umbra/base/bridge/openpgl/openpgl.h"

#include <openpgl/version.h>

#include <expected>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::openpgl {

std::expected<void, core::Error> Initialize() {
  UMBRA_LOG_DEBUG(kPgl, "Open PGL {}", OPENPGL_VERSION);
  return {};
}

}  // namespace umbra::base::bridge::openpgl
