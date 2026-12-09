// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks what the log of core reports, and to whom: a message whose level
// the filter enables reaches the sink installed, with its level, component
// and origin, unformatted; one it disables, or any message while no sink is
// installed, is neither formatted nor reported. How a message looks on
// stderr is the app's (tests/umbra/log_output_test.cc).

#include "umbra/core/log.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "diagnostics_capture.h"

namespace umbra::core {
namespace {

using ::umbra::core::testing::LogCapture;
using ::umbra::core::testing::LoggedMessage;

// A message the filter enables reaches the sink as it was logged, with its
// level and component, and the source line of the caller: the sink formats
// it, not core.
TEST(LogTest, AnEnabledMessageReachesTheSinkUnformatted) {
  const LogCapture capture;
  const std::uint32_t line = __LINE__ + 1;
  UMBRA_LOG_WARNING(kGpu, "{} of {} GPUs", 1, 2);

  const std::vector<LoggedMessage> messages = capture.Messages();
  ASSERT_EQ(messages.size(), 1U);
  EXPECT_EQ(messages[0].level, LogLevel::kWarning);
  EXPECT_EQ(messages[0].component, LogComponent::kGpu);
  EXPECT_EQ(messages[0].message, "1 of 2 GPUs");
  EXPECT_TRUE(messages[0].file.ends_with("log_test.cc")) << messages[0].file;
  EXPECT_EQ(messages[0].line, line);
}

// The filter enables a level per component, and the more severe ones: at
// the default, info and above show; with the device component at debug,
// its debug messages show and the GPU's do not. A disabled message's
// arguments are not even evaluated.
TEST(LogTest, TheFilterEnablesLevelsPerComponent) {
  LogFilter filter;
  filter.SetThreshold(LogComponent::kDevice, LogLevel::kDebug);
  const LogCapture capture(filter);
  int evaluated = 0;
  UMBRA_LOG_DEBUG(kGpu, "{}", ++evaluated);
  UMBRA_LOG_DEBUG(kDevice, "device detail");
  UMBRA_LOG_INFO(kGpu, "gpu info");
  Log(LogLevel::kFatal, LogComponent::kCore, "gave up");

  EXPECT_EQ(evaluated, 0);
  EXPECT_EQ(capture.Text(), "device detail\ngpu info\ngave up\n");
  EXPECT_TRUE(IsLogEnabled(LogComponent::kDevice, LogLevel::kDebug));
  EXPECT_FALSE(IsLogEnabled(LogComponent::kDevice, LogLevel::kTrace));
  EXPECT_FALSE(IsLogEnabled(LogComponent::kGpu, LogLevel::kDebug));
}

// With no sink installed, as for a library used without the app, nothing
// is enabled, so nothing is formatted, and a message logged goes nowhere.
TEST(LogTest, NothingIsEnabledWithoutASink) {
  SetLogFilter(LogFilter(LogLevel::kTrace));
  int evaluated = 0;
  UMBRA_LOG_INFO(kCore, "{}", ++evaluated);
  LogAt(LogLevel::kFatal, LogComponent::kCore, "lost", {});

  EXPECT_EQ(evaluated, 0);
  EXPECT_FALSE(IsLogEnabled(LogComponent::kCore, LogLevel::kFatal));
  SetLogFilter(LogFilter());
}

}  // namespace
}  // namespace umbra::core
