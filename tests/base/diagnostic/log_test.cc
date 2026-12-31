// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks what the log reports, and to whom. The tests check these
// properties:
//
// - A message whose level the filter enables reaches the installed sink.
//   It comes with its level, component and origin, and no prefix.
// - A message the filter disables is neither formatted nor reported.
// - With no sink installed, no message is formatted or reported.
//
// How a message looks on stderr belongs to the app
// (tests/umbra/log_output_test.cc).

#include "umbra/base/diagnostic/log.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "diagnostics_capture.h"

namespace umbra::base::diagnostic {
namespace {

using ::umbra::base::diagnostic::testing::LogCapture;
using ::umbra::base::diagnostic::testing::LoggedMessage;

// An enabled message reaches the sink as it was logged. A warning from the
// GPU arrives with its level, its component and the caller's source line.
// The log puts the arguments into the message, and adds nothing else.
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

// The filter enables a level per component, and the more severe levels.
// The device component is at debug, and the rest at the default, info. A
// debug message of the device shows. A debug message of the GPU does not,
// and its arguments are not evaluated.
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

// With no sink installed, no level is enabled. That is the case of a
// library used without the app. The filter enables trace, yet the info
// message's arguments are not evaluated. A fatal message goes nowhere.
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
}  // namespace umbra::base::diagnostic
