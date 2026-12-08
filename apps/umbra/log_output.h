// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra shows the messages the libraries log
// (docs/adr/0002-cli-diagnostics-on-stderr.md): the sink of core's log
// (include/umbra/core/log.h) that writes them on stderr, one line per
// line of a message,
//
//   fatal: cannot open 'scene.usda': No such file or directory
//   Rendering 1920x1080 on cpu0, gpu0
//   debug: gpu: device 0: RTX 5090 (sm_120)
//   12:34:56.789012 src/device/gpu/module.cc:161 trace: gpu: frame 12: 38.2 ms
//
// and the UMBRA_LOG variable that sets which levels show and where. Fatal
// errors, errors, warnings and info, which is for the user and has no
// prefix, are shown unless -q hides warnings and info; debug and trace are
// enabled per component by UMBRA_LOG, which can send them to a file. On
// stderr, the lines go above the progress line (progress_output.h), through
// the writer they share (stderr_output.h). Results go to stdout and are not
// diagnostics.

#ifndef UMBRA_APPS_UMBRA_LOG_OUTPUT_H_
#define UMBRA_APPS_UMBRA_LOG_OUTPUT_H_

#include <array>
#include <expected>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::diagnostics {

// What -q and UMBRA_LOG ask of the log: the threshold of every component,
// and where its debug and trace messages go. A destination is empty for
// stderr, a file descriptor from 2 to 9 ("3"), or the absolute path of a
// file the messages are appended to.
class LogSettings {
 public:
  // Every component at `threshold`, to stderr.
  explicit LogSettings(core::LogLevel threshold = core::LogLevel::kInfo);

  // The thresholds, for core's log.
  [[nodiscard]] const core::LogFilter& filter() const { return filter_; }
  // Where `component`'s debug and trace messages go; see the class. The
  // view lives until the destination is set again.
  [[nodiscard]] std::string_view destination(
      core::LogComponent component) const;

  // Sets the threshold of every component.
  void SetThreshold(core::LogLevel threshold);
  // Sets the threshold of one component.
  void SetThreshold(core::LogComponent component, core::LogLevel threshold);
  // Sets the destination of every component.
  void SetDestination(std::string_view destination);
  // Sets the destination of one component.
  void SetDestination(core::LogComponent component,
                      std::string_view destination);

 private:
  // The threshold of each component.
  core::LogFilter filter_;
  // The destination of each component, indexed by LogComponent; empty for
  // stderr.
  std::array<std::string, core::kLogComponentCount> destinations_{};
};

// Parses settings in UMBRA_LOG's syntax: comma-separated entries, each a
// level for every component ("debug") or a component and its level
// ("gpu=trace"), optionally followed by a destination
// ("gpu=trace:/tmp/gpu.log", "debug:3"), applied in order onto `base`;
// empty entries are ignored. Levels are debug and trace: the others are
// always shown. Fails with kInvalidArgument, naming the bad entry.
[[nodiscard]] std::expected<LogSettings, core::Error> ParseLogSettings(
    std::string_view spec, const LogSettings& base = LogSettings());

// Shows the messages core's log reports from now on at the default
// settings, info and more severe on stderr, which open no file and so
// cannot fail: what umbra shows before it has read -q and UMBRA_LOG. Call
// it first thing at startup.
void InstallLogging();

// Shows the messages core's log reports from now on, as `settings` asks:
// sets core's filter, opens the files the settings name, and installs the
// sink that writes the messages there or on stderr. Call it at startup,
// with the settings of -q and UMBRA_LOG, before other threads log. Fails with
// kUnavailable when a file cannot be opened, and then keeps the settings
// it had.
[[nodiscard]] std::expected<void, core::Error> ConfigureLogging(
    const LogSettings& settings);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_APPS_UMBRA_LOG_OUTPUT_H_
