// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OpenSubdiv bridge points OpenSubdiv's messages at umbra's log. The
// messages come from Far, the layer of OpenSubdiv that splits a mesh. Far
// reports errors and warnings through two C callbacks that the whole process
// shares.
//
// Initialize takes two steps:
// 1. Install LogError and LogWarning as Far's callbacks.
// 2. Log the version OpenSubdiv was built as, from its version macros.

#include "umbra/base/bridge/opensubdiv/opensubdiv.h"

#include <opensubdiv/far/error.h>
#include <opensubdiv/version.h>

#include <expected>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::opensubdiv {
namespace {

// OpenSubdiv's Far layer, which holds topology refinement and the
// diagnostics hooks.
namespace far = ::OpenSubdiv::Far;

using ::umbra::base::diagnostic::LogComponent;
using ::umbra::base::diagnostic::LogLevel;

// OpenSubdiv's error callback. Every type of error OpenSubdiv reports is an
// error to umbra, the fatal type included. OpenSubdiv goes on after this
// callback returns. It does not end the process.
void LogError(far::ErrorType /*type*/, const char* const message) {
  diagnostic::Log(LogLevel::kError, LogComponent::kOsd,
                  std::string_view(message));
}

// OpenSubdiv's warning callback. A warning to OpenSubdiv is a warning to
// umbra, such as a topology the refiner repaired or ignored.
void LogWarning(const char* const message) {
  diagnostic::Log(LogLevel::kWarning, LogComponent::kOsd,
                  std::string_view(message));
}

}  // namespace

std::expected<void, core::Error> Initialize() {
  far::SetErrorCallback(LogError);
  far::SetWarningCallback(LogWarning);
  UMBRA_LOG_DEBUG(kOsd, "OpenSubdiv {}.{}.{}", OPENSUBDIV_VERSION_MAJOR,
                  OPENSUBDIV_VERSION_MINOR, OPENSUBDIV_VERSION_PATCH);
  return {};
}

}  // namespace umbra::base::bridge::opensubdiv
