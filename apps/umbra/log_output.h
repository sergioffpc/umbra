// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra shows the messages that the libraries log
// (docs/adr/0002-cli-diagnostics-on-stderr.md). This file holds the sink of
// diagnostic's log (include/umbra/base/diagnostic/log.h), and the UMBRA_LOG
// variable that sets which levels show and where.
//
// The sink writes each line of a message as one line on stderr:
//
//   fatal: cannot open 'scene.usda': No such file or directory
//   Rendering 1920x1080 on cpu0, gpu0
//   debug: gpu: device 0: RTX 5090 (sm_120)
//   12:34:56.789012 src/device/gpu/module.cc:161 trace: gpu: frame 12: 38.2 ms
//
// Fatal errors, errors, warnings and info show by default. Info is for the
// user and has no prefix. The -q option hides warnings and info.
// UMBRA_LOG enables debug and trace per component, and can send them to a
// file. On stderr, the lines go above the progress line (progress_output.h).
// They pass through the writer that both share (stderr_output.h). Results go
// to stdout and are not diagnostics.

#pragma once

#include <array>
#include <expected>
#include <string>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// What -q and UMBRA_LOG ask of the log. LogSettings holds the threshold of
// every component, and where its debug and trace messages go. A destination
// is one of:
// - empty, for stderr;
// - a file descriptor from 2 to 9, such as "3";
// - the absolute path of a file that the messages are appended to.
class LogSettings {
 public:
  // Sets every component to `threshold`, with its messages on stderr.
  explicit LogSettings(
      base::diagnostic::LogLevel threshold = base::diagnostic::LogLevel::kInfo);

  // The threshold of each component, in the form diagnostic's log takes.
  [[nodiscard]] const base::diagnostic::LogFilter& filter() const {
    return filter_;
  }
  // Where `component`'s debug and trace messages go. See the class. The
  // view lives until the destination is set again.
  [[nodiscard]] std::string_view destination(
      base::diagnostic::LogComponent component) const;

  // Sets the threshold of every component.
  void SetThreshold(base::diagnostic::LogLevel threshold);
  // Sets the threshold of one component.
  void SetThreshold(base::diagnostic::LogComponent component,
                    base::diagnostic::LogLevel threshold);
  // Sets the destination of every component.
  void SetDestination(std::string_view destination);
  // Sets the destination of one component.
  void SetDestination(base::diagnostic::LogComponent component,
                      std::string_view destination);

 private:
  // The threshold of each component.
  base::diagnostic::LogFilter filter_;
  // The destination of each component, indexed by LogComponent; empty for
  // stderr.
  std::array<std::string, base::diagnostic::kLogComponentCount> destinations_{};
};

// Parses settings in UMBRA_LOG's syntax, a list of entries split by commas.
// An entry is one of:
// - a level for every component, such as "debug";
// - a component and its level, such as "gpu=trace".
// Either may end with a destination: "gpu=trace:/tmp/gpu.log", "debug:3".
// The entries apply in order onto `base`, and empty entries are ignored.
// The levels are debug and trace, because the others show by default. Fails
// with kInvalidArgument, naming the bad entry.
[[nodiscard]] std::expected<LogSettings, base::core::Error> ParseLogSettings(
    std::string_view spec, const LogSettings& base = LogSettings());

// Shows the messages that diagnostic's log reports from this call on, at the
// default settings. Info and the more severe levels go to stderr. The
// default settings open no file, so this call cannot fail. They are what
// umbra shows before it reads -q and UMBRA_LOG. Call it first at startup.
void InstallLogging();

// Shows the messages that diagnostic's log reports from this call on, as
// `settings` asks. It opens the files that the settings name, sets diagnostic's
// filter, and installs the sink that writes there or on stderr. Call it at
// startup with the settings of -q and UMBRA_LOG, before other threads log.
// Fails with kUnavailable when a file cannot be opened. The settings in
// force then stay as they were.
[[nodiscard]] std::expected<void, base::core::Error> ConfigureLogging(
    const LogSettings& settings);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
