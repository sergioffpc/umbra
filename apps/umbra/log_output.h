// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra shows the messages of its log to a person
// (docs/adr/0002-cli-diagnostics-on-stderr.md).
//
// umbra's libraries say what happens in messages, and do not know who reads
// them. They hand each message to the log
// (include/umbra/base/diagnostic/log.h). There, a filter decides whether
// anybody wants the message, and a sink shows it. This file holds the sink of
// the umbra command, and the variable UMBRA_LOG, which sets the filter.
//
// The lines. The sink writes each line of a message as one line on stderr. The
// start of the line says how severe the message is:
//
//   fatal: cannot open 'scene.usda': No such file or directory
//   Rendering 1920x1080 on cpu0, gpu0
//   debug: gpu: device 0: RTX 5090 (sm_120)
//   12:34:56.789012 src/device/gpu/module.cc:161 trace: gpu: frame 12: 38.2 ms
//
// The second line is of the level info. Info is for the user, and has no
// prefix. The two last lines are for developers. They also name the component,
// the part of umbra that the message comes from. A trace line adds the time and
// the line of code that logged it.
//
// What shows. Fatal errors, errors, warnings and info show by default. The
// option -q hides warnings and info. UMBRA_LOG turns on debug and trace, for
// all components or for some. It can also send those two levels to a file.
//
// On stderr, the lines go above the progress line (progress_output.h). Both
// pass through one writer, which keeps them apart (stderr_output.h). The
// results of a command, such as the list of `umbra devices`, go to stdout. They
// are not messages of the log.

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

// What -q and UMBRA_LOG ask of the log. LogSettings holds two things for each
// component: its threshold, the least severe level that shows, and the
// destination of its debug and trace messages. A destination is one of:
// - empty, for stderr;
// - a file descriptor from 2 to 9, such as "3";
// - the absolute path of a file that the messages are appended to.
class LogSettings {
 public:
  // Sets every component to `threshold`, with its messages on stderr.
  explicit LogSettings(
      base::diagnostic::LogLevel threshold = base::diagnostic::LogLevel::kInfo);

  // The threshold of each component, in the form the log takes.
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

// Shows the messages that the log reports from this call on, at the default
// settings. Info and the more severe levels go to stderr. The
// default settings open no file, so this call cannot fail. They are what
// umbra shows before it reads -q and UMBRA_LOG. Call it first at startup.
void InstallLogging();

// Shows the messages that the log reports from this call on, as `settings`
// asks. It opens the files that the settings name, sets the log's filter, and
// installs the sink that writes there or on stderr. Call it at startup with
// the settings of -q and UMBRA_LOG, before other threads log.
// Fails with kUnavailable when a file cannot be opened. The settings in
// force then stay as they were.
[[nodiscard]] std::expected<void, base::core::Error> ConfigureLogging(
    const LogSettings& settings);

}  // namespace umbra::diagnostics

UMBRA_ASSUME_NONNULL_END
