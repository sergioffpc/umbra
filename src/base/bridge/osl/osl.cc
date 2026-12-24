// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OSL bridge logs OSL's messages and measures OSL's batch width.
// include/umbra/base/bridge/osl/osl.h says what a shader, a shading system and
// a batch are.
//
// The batch width is measured in three steps:
// 1. Create a shading system, on OSL's base renderer services, the least that
//    OSL needs of a renderer. It reports to umbra's error handler. It allows
//    fused multiply-add, which batched execution needs.
// 2. Ask the shading system to configure batched execution at 16 lanes, then at
// 8. The first width it accepts is the batch width. The width is 0 when it
//    accepts none, or when OSL is built without batched execution.
// 3. Remember the result for the process.

#include "umbra/base/bridge/osl/osl.h"

#include <OSL/oslconfig.h>
#include <OSL/oslversion.h>
// The definition of ErrorHandler, which LogErrorHandler derives from. The
// name OIIO:: comes from nsversions.h.
#include <OpenImageIO/errorhandler.h>  // IWYU pragma: keep
#include <OpenImageIO/nsversions.h>

#include <expected>
#include <string>

// What only batched shading uses. oslconfig.h defines OSL_USE_BATCHED.
#if OSL_USE_BATCHED
#include <OSL/oslexec.h>
#include <OSL/rendererservices.h>

#include <algorithm>
#include <array>
#include <exception>
#endif

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::osl {
namespace {

using ::umbra::base::diagnostic::LogComponent;
using ::umbra::base::diagnostic::LogLevel;

// Returns umbra's log level for an OpenImageIO error code. OSL's shading
// systems report with these codes.
LogLevel LevelOf(int code) {
  switch (code) {
    case OIIO::ErrorHandler::EH_ERROR:
    case OIIO::ErrorHandler::EH_SEVERE:
      return LogLevel::kError;
    case OIIO::ErrorHandler::EH_WARNING:
      return LogLevel::kWarning;
    default:
      // OSL's info messages are details of its work, like its debug ones.
      return LogLevel::kDebug;
  }
}

// The error handler of the process's shading systems. Every message goes to
// umbra's log, which filters it by level.
class LogErrorHandler final : public OIIO::ErrorHandler {
 public:
  // Logs `message` at umbra's level for `code`.
  void operator()(int code, const std::string& message) override {
    diagnostic::Log(LevelOf(code), LogComponent::kOsl, message);
  }
};

// Returns the error handler of every shading system of the process. The
// handler outlives them all.
LogErrorHandler& ProcessHandler() {
  static LogErrorHandler handler;
  return handler;
}

// OSL_USE_BATCHED is 0 on arm64. There OSL is built without batched
// shading (third_party/config/OpenShadingLanguage.cmake).
#if OSL_USE_BATCHED
// The batch widths umbra's OSL is built for, widest first. 16 floats fill
// an AVX-512 register, and 8 fill an AVX2 one.
constexpr std::array kBatchWidths = {16, 8};

// Returns the widest of kBatchWidths that `shading` can be configured for,
// or 0.
int WidestBatch(OSL::ShadingSystem& shading) {
  const auto* const width =
      std::ranges::find_if(kBatchWidths, [&shading](int candidate) {
        return shading.configure_batch_execution_at(candidate);
      });
  return width == kBatchWidths.end() ? 0 : *width;
}
#endif

// Returns the widest batch a shading system can be configured for on this
// CPU, or 0. A failure is logged as a warning and gives 0.
int MeasureBatchWidth() {
#if OSL_USE_BATCHED
  try {
    // OSL needs a renderer. The base renderer is enough to configure a
    // batch.
    OSL::RendererServices renderer;
    OSL::ShadingSystem shading(&renderer, nullptr, &ProcessHandler());
    // Batched execution needs fused multiply-add to be allowed.
    shading.attribute("llvm_jit_fma", 1);
    return WidestBatch(shading);
  } catch (const std::exception& error) {
    UMBRA_LOG_WARNING(kOsl, "cannot configure batched shading: {}",
                      error.what());
  }
#endif
  return 0;
}

}  // namespace

int BatchWidth() {
  static const int kWidth = MeasureBatchWidth();
  return kWidth;
}

std::expected<void, core::Error> Initialize() {
  LogErrorHandler& handler = ProcessHandler();
  handler.verbosity(
      diagnostic::IsLogEnabled(LogComponent::kOsl, LogLevel::kDebug)
          ? OIIO::ErrorHandler::VERBOSE
          : OIIO::ErrorHandler::NORMAL);
  UMBRA_LOG_DEBUG(kOsl, "OSL {}", OSL_LIBRARY_VERSION_STRING);
  return {};
}

}  // namespace umbra::base::bridge::osl
