// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the OptiX bridge creates and destroys a context and what is compiled
// on it.
//
// 1. A context is created on the CUDA context that the runtime made
//    current. The context's callback logs OptiX's warnings and errors as
//    warnings, and its other messages at debug level. Among those, the disk
//    cache says whether it held each module looked up, which the callback
//    keeps as the context's last lookup.
// 2. A context destroyed in a destructor logs its failure. The destroyers
//    of modules, program groups and pipelines ignore theirs.

#include "umbra/base/bridge/optix/owners.h"

#include <optix_host.h>
#include <optix_stubs.h>
#include <optix_types.h>

#include <atomic>
#include <exception>
#include <format>
#include <memory>
#include <string_view>
#include <utility>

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
// levels are 1 fatal, 2 error, 3 warning and 4 print.
constexpr unsigned kWarningLevel = 3;
// The level the context asks OptiX for, with the levels below it: print, the
// level of the disk cache's messages.
constexpr unsigned kPrintLevel = 4;

// The tag of the disk cache's messages, and how the message about a module
// looked up begins.
constexpr std::string_view kCacheTag = "DISKCACHE";
constexpr std::string_view kCacheHit = "Cache hit for key";
constexpr std::string_view kCacheMiss = "Cache miss for key";

// Keeps in `lookup` what the disk cache's `message` says of a module, when it
// says something of one.
void NoteLookup(std::string_view message, std::atomic<CacheLookup>& lookup) {
  if (message.starts_with(kCacheHit)) {
    lookup.store(CacheLookup::kHit, std::memory_order_relaxed);
  } else if (message.starts_with(kCacheMiss)) {
    lookup.store(CacheLookup::kMiss, std::memory_order_relaxed);
  }
}

// The context's log callback. It logs OptiX's warnings and errors as
// warnings, and its print messages, such as the disk cache's, at trace level.
// `data` is the context's last lookup, which the disk cache's messages set.
void LogFromOptix(unsigned level, const char* UMBRA_NULLABLE tag,
                  const char* UMBRA_NULLABLE message,
                  void* UMBRA_NULLABLE data) {
  // The copies drop the nullability, which string_view does not take.
  if (const char *const cache_tag = tag, *const cache_message = message;
      data != nullptr && cache_tag != nullptr && cache_message != nullptr &&
      std::string_view(cache_tag) == kCacheTag) {
    NoteLookup(cache_message, *static_cast<std::atomic<CacheLookup>*>(data));
  }
  const diagnostic::LogLevel umbra_level = level <= kWarningLevel
                                               ? diagnostic::LogLevel::kWarning
                                               : diagnostic::LogLevel::kTrace;
  // Most of the messages of the print level are not shown, and are not made.
  if (Logging().For(umbra_level) == nullptr) {
    return;
  }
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
  auto lookup = std::make_unique<std::atomic<CacheLookup>>(CacheLookup::kNone);
  OptixDeviceContextOptions options{};
  options.logCallbackFunction = LogFromOptix;
  options.logCallbackData = lookup.get();
  options.logCallbackLevel = kPrintLevel;
  OptixDeviceContext context = nullptr;
  // A null CUDA context means the current one, which the runtime made for
  // the current GPU.
  return Check(optixDeviceContextCreate(nullptr, &options, &context), what)
      .transform([&] { return DeviceContext(context, std::move(lookup)); });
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
