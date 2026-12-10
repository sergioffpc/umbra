// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OpenSubdiv bridge's implementation: OpenSubdiv's Far layer reports
// errors and warnings through two process-wide C callbacks, which this file
// points at umbra's log.
//
// 1. Initialize installs LogError and LogWarning as Far's callbacks.
// 2. It logs the version OpenSubdiv was built as, from its version macros.

#include "umbra/ext/opensubdiv/opensubdiv.h"

#include <opensubdiv/far/error.h>
#include <opensubdiv/version.h>

#include <expected>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::ext::opensubdiv {
namespace {

// OpenSubdiv's Far layer: topology refinement, and the diagnostics hooks.
namespace far = ::OpenSubdiv::Far;

using ::umbra::core::LogComponent;
using ::umbra::core::LogLevel;

// OpenSubdiv's error callback. Every kind of error it reports is an error to
// umbra; a fatal one ends the process inside OpenSubdiv after this returns.
void LogError(far::ErrorType /*type*/, const char* const message) {
  core::Log(LogLevel::kError, LogComponent::kOsd, std::string_view(message));
}

// OpenSubdiv's warning callback: a warning to umbra, such as a topology the
// refiner repaired or ignored.
void LogWarning(const char* const message) {
  core::Log(LogLevel::kWarning, LogComponent::kOsd, std::string_view(message));
}

}  // namespace

std::expected<void, core::Error> Initialize() {
  far::SetErrorCallback(LogError);
  far::SetWarningCallback(LogWarning);
  UMBRA_LOG_DEBUG(kOsd, "OpenSubdiv {}.{}.{}", OPENSUBDIV_VERSION_MAJOR,
                  OPENSUBDIV_VERSION_MINOR, OPENSUBDIV_VERSION_PATCH);
  return {};
}

}  // namespace umbra::ext::opensubdiv
