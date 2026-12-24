// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How OpenUSD is set up for the process.
//
// 1. Initialize registers a delegate with Tf, OpenUSD's base library, once. Tf
//    hands the delegate each error, warning and status that OpenUSD posts. The
//    delegate logs it as the usd component, at the matching level. It skips the
//    messages that OpenUSD posts as quiet.
// 2. TF_DEBUG output goes to stderr, which keeps stdout for results.
// 3. Initialize loads the plugin registry and looks up the .usda file format.
//    OpenUSD reads files through plugins, so finding the format proves that
//    they are in place. Without them no stage opens.
// 4. Initialize logs at debug the plugin count, OpenUSD's thread count on the
//    process's oneTBB pool, and OpenUSD's version.

#include "umbra/base/bridge/usd/usd.h"

#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/callContext.h>
#include <pxr/base/tf/debug.h>
#include <pxr/base/tf/diagnosticLite.h>
#include <pxr/base/tf/diagnosticMgr.h>
#include <pxr/base/tf/error.h>
#include <pxr/base/tf/status.h>
#include <pxr/base/tf/warning.h>
#include <pxr/base/work/threadLimits.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/fileFormat.h>

#include <exception>
#include <expected>
#include <format>
#include <string>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"

namespace umbra::base::bridge::usd {

namespace pxr = PXR_NS;

namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::diagnostic::LogComponent;
using ::umbra::base::diagnostic::LogLevel;

// Routes OpenUSD's diagnostics into umbra's log. Once a delegate is
// registered, Tf prints nothing of its own, except fatal errors. Tf still
// reports a fatal error, then aborts. Tf may call the delegate from any
// thread.
class LogDelegate final : public pxr::TfDiagnosticMgr::Delegate {
 public:
  // Logs an error at error level. A coding error also names the function
  // that posted it, because it points at a bug rather than at the scene.
  void IssueError(const pxr::TfError& error) override {
    if (error.GetQuiet()) {
      return;
    }
    if (error.GetDiagnosticCode() == pxr::TF_DIAGNOSTIC_CODING_ERROR_TYPE) {
      diagnostic::Log(
          LogLevel::kError, LogComponent::kUsd,
          std::format("coding error in {}: {}",
                      error.GetContext().GetFunction(), error.GetCommentary()));
      return;
    }
    diagnostic::Log(LogLevel::kError, LogComponent::kUsd,
                    error.GetCommentary());
  }

  // Logs a fatal error at fatal level, before Tf aborts.
  void IssueFatalError(const pxr::TfCallContext& context,
                       const std::string& message) override {
    diagnostic::Log(LogLevel::kFatal, LogComponent::kUsd,
                    std::format("in {}: {}", context.GetFunction(), message));
  }

  // Logs a status message, one of OpenUSD's progress notes, at debug level.
  void IssueStatus(const pxr::TfStatus& status) override {
    if (!status.GetQuiet()) {
      diagnostic::Log(LogLevel::kDebug, LogComponent::kUsd,
                      status.GetCommentary());
    }
  }

  // Logs a warning at warning level.
  void IssueWarning(const pxr::TfWarning& warning) override {
    if (!warning.GetQuiet()) {
      diagnostic::Log(LogLevel::kWarning, LogComponent::kUsd,
                      warning.GetCommentary());
    }
  }
};

// Registers the process's delegate, once. The delegate is never removed,
// because Tf may report until the process exits.
void RouteDiagnostics() {
  static LogDelegate delegate;
  static const bool kRegistered = [] {
    pxr::TfDiagnosticMgr::GetInstance().AddDelegate(&delegate);
    return true;
  }();
  static_cast<void>(kRegistered);
}

// Loads the plugin registry and checks that the file formats are among the
// plugins. Without them no stage opens. Logs the plugin count at debug.
std::expected<void, Error> LoadPlugins() {
  const pxr::PlugRegistry& registry = pxr::PlugRegistry::GetInstance();
  if (!pxr::SdfFileFormat::FindByExtension("usda")) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        "OpenUSD: no plugin reads .usda files; its plugins (lib/usd) are not "
        "next to its libraries"));
  }
  UMBRA_LOG_DEBUG(kUsd, "{} plugins", registry.GetAllPlugins().size());
  return {};
}

}  // namespace

std::expected<void, Error> Initialize() {
  RouteDiagnostics();
  // TF_DEBUG output goes to stdout by default, which carries only results.
  // Tf writes the output to a file, so it cannot go through the log.
  pxr::TfDebug::SetOutputFile(stderr);
  try {
    if (auto loaded = LoadPlugins(); !loaded.has_value()) {
      return loaded;
    }
  } catch (const std::exception& error) {
    return std::unexpected(Error(
        ErrorCode::kUnavailable,
        std::format("OpenUSD: cannot load its plugins: {}", error.what())));
  }
  // OpenUSD runs on the process's oneTBB pool. umbra sets no limit of its
  // own, and PXR_WORK_THREAD_LIMIT still applies.
  UMBRA_LOG_DEBUG(kUsd, "{} threads", pxr::WorkGetConcurrencyLimit());
  UMBRA_LOG_DEBUG(kUsd, "OpenUSD {}.{:02}", PXR_MINOR_VERSION,
                  PXR_PATCH_VERSION);
  return {};
}

}  // namespace umbra::base::bridge::usd
