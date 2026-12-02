// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The OSL bridge: the error handler of its shading systems and the
// measure of its batch width. What a shader and a closure are is
// summarised in include/umbra/ext/osl/osl.h.
//
// How the batch width is measured:
//   1. Create a shading system on OSL's base renderer services, reporting
//      to umbra's error handler, with fused multiply-add allowed, which
//      batched execution needs.
//   2. Ask it to configure batched execution at 16 lanes, then 8; the
//      first it accepts is the width, 0 when it accepts none or OSL is
//      built without batched execution.
//   3. Remember the result for the process.

#include "umbra/ext/osl/osl.h"

#include <OSL/oslconfig.h>
#include <OSL/oslversion.h>
// The definition of ErrorHandler, which LogErrorHandler derives from; the
// name reaches OIIO:: through nsversions.h.
#include <OpenImageIO/errorhandler.h>  // IWYU pragma: keep
#include <OpenImageIO/nsversions.h>

#include <expected>
#include <string>

// What only batched shading uses; oslconfig.h defines OSL_USE_BATCHED.
#if OSL_USE_BATCHED
#include <OSL/oslexec.h>
#include <OSL/rendererservices.h>

#include <algorithm>
#include <array>
#include <exception>
#endif

#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::ext::osl {
namespace {

using ::umbra::core::LogComponent;
using ::umbra::core::LogLevel;

// umbra's level for an OpenImageIO error code, which OSL's shading systems
// report with.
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

// The error handler of the process's shading systems: every message goes to
// umbra's log, which filters it by level.
class LogErrorHandler final : public OIIO::ErrorHandler {
 public:
  // Logs `message` at umbra's level for `code`.
  void operator()(int code, const std::string& message) override {
    core::Log(LevelOf(code), LogComponent::kOsl, message);
  }
};

// The error handler of every shading system of the process, which it
// outlives.
LogErrorHandler& ProcessHandler() {
  static LogErrorHandler handler;
  return handler;
}

// OSL_USE_BATCHED is 0 on arm64, where OSL is built without batched
// shading (third_party/config/OpenShadingLanguage.cmake).
#if OSL_USE_BATCHED
// The batch widths umbra's OSL is built for, widest first: 16 floats fill
// an AVX-512 register, 8 an AVX2 one.
constexpr std::array kBatchWidths = {16, 8};

// The widest of kBatchWidths `shading` can be configured for, or 0.
int WidestBatch(OSL::ShadingSystem& shading) {
  const auto* const width =
      std::ranges::find_if(kBatchWidths, [&shading](int candidate) {
        return shading.configure_batch_execution_at(candidate);
      });
  return width == kBatchWidths.end() ? 0 : *width;
}
#endif

// The widest batch a shading system can be configured for on this CPU, or
// 0; a failure is logged as a warning and gives 0.
int MeasureBatchWidth() {
#if OSL_USE_BATCHED
  try {
    // OSL needs a renderer; the base one does for configuring a batch.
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
  handler.verbosity(core::IsLogEnabled(LogComponent::kOsl, LogLevel::kDebug)
                        ? OIIO::ErrorHandler::VERBOSE
                        : OIIO::ErrorHandler::NORMAL);
  UMBRA_LOG_DEBUG(kOsl, "OSL {}", OSL_LIBRARY_VERSION_STRING);
  return {};
}

}  // namespace umbra::ext::osl
