// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OptiX bridge creates and destroys a context and what is compiled
// on it.
//
// 1. A context is created on the CUDA context that the runtime made
//    current. The context's callback logs OptiX's warnings and errors.
// 2. A context destroyed in a destructor logs its failure. The destroyers
//    of modules, program groups and pipelines ignore theirs.

#include "umbra/base/bridge/optix/owners.h"

#include <optix_host.h>
#include <optix_stubs.h>
#include <optix_types.h>

#include <exception>
#include <format>

#include "log.h"
#include "umbra/base/bridge/optix/errors.h"
#include "umbra/base/core/handle_owner.h"
#include "umbra/base/core/lazy_format.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/log_hook.h"

namespace umbra::base::bridge::optix {
namespace {

// The most verbose of OptiX's log levels that umbra logs as a warning. The
// levels are 1 fatal, 2 error, 3 warning and 4 print. The context asks
// OptiX for this level and the levels below it only.
constexpr unsigned kWarningLevel = 3;

// The context's log callback. It logs OptiX's warnings and errors as
// warnings, and any other message at debug level.
void LogFromOptix(unsigned level, const char* UMBRA_NULLABLE tag,
                  const char* UMBRA_NULLABLE message,
                  void* UMBRA_NULLABLE /*data*/) {
  const diagnostic::LogLevel umbra_level = level <= kWarningLevel
                                               ? diagnostic::LogLevel::kWarning
                                               : diagnostic::LogLevel::kDebug;
  try {
    Logging().Log(umbra_level,
                  std::format("OptiX: {}: {}", tag == nullptr ? "" : tag,
                              message == nullptr ? "" : message));
  } catch (const std::exception& error) {
    Logging().Log(umbra_level, error.what());
  }
}

}  // namespace

void DeviceContext::DestroyLogged(OptixDeviceContext context) {
  try {
    if (auto destroyed = Check(optixDeviceContextDestroy(context),
                               "cannot destroy a context");
        !destroyed.has_value()) {
      Logging().Log(diagnostic::LogLevel::kWarning, destroyed.error());
    }
  } catch (const std::exception& error) {
    Logging().Log(diagnostic::LogLevel::kWarning, error.what());
  }
}

Result<DeviceContext> DeviceContext::Create(const core::LazyFormat& what) {
  OptixDeviceContextOptions options{};
  options.logCallbackFunction = LogFromOptix;
  options.logCallbackLevel = kWarningLevel;
  OptixDeviceContext context = nullptr;
  // A null CUDA context means the current one, which the runtime made for
  // the current GPU.
  return Check(optixDeviceContextCreate(nullptr, &options, &context), what)
      .transform([&] { return DeviceContext(context); });
}

Result<void> DeviceContext::Destroy(const core::LazyFormat& what) {
  if (context_.get() == nullptr) {
    return {};
  }
  return Check(optixDeviceContextDestroy(context_.release()), what);
}

void DestroyModule(OptixModule module) {
  static_cast<void>(optixModuleDestroy(module));
}

void DestroyProgramGroup(OptixProgramGroup group) {
  static_cast<void>(optixProgramGroupDestroy(group));
}

void DestroyPipeline(OptixPipeline pipeline) {
  static_cast<void>(optixPipelineDestroy(pipeline));
}

}  // namespace umbra::base::bridge::optix
