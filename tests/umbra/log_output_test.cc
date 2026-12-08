// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the log as a user sees it on stderr (apps/umbra/log_output.h,
// docs/adr/0002-cli-diagnostics-on-stderr.md): each line of a message
// carries its level's prefix, none for info, and a trace line its time and
// origin up to column 40; UMBRA_LOG enables debug and trace per component
// and sends them to a file; and a bad UMBRA_LOG or a file that cannot be
// opened is refused, saying why. Each test reads stderr back from a file in
// memory (stderr_capture.h).

#include "log_output.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <string>

#include "stderr_capture.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"

namespace umbra::umbra {
namespace {

using ::umbra::core::ErrorCode;
using ::umbra::core::LogComponent;
using ::umbra::core::LogLevel;
using ::umbra::diagnostics::ConfigureLogging;
using ::umbra::diagnostics::LogSettings;
using ::umbra::diagnostics::ParseLogSettings;

// Puts the log's default settings back after each test, which sets its
// own, so that the tests do not see each other's settings.
class LogOutputTest : public testing::Test {
 protected:
  void TearDown() override {
    ASSERT_TRUE(ConfigureLogging(LogSettings()).has_value());
  }
};

// Fatal errors, errors and warnings are prefixed with their level; info,
// which is for the user, has none; debug names its component. Each line
// of a message gets the prefix, and a trailing newline adds no empty line.
TEST_F(LogOutputTest, EachLineCarriesItsLevelsPrefix) {
  ASSERT_TRUE(ConfigureLogging(LogSettings(LogLevel::kDebug)).has_value());
  const StderrCapture capture;
  core::Log(LogLevel::kFatal, LogComponent::kCore,
            "cannot open 'scene.usda': No such file or directory");
  UMBRA_LOG_ERROR(kCore, "unknown device '{}'", "gpu3");
  UMBRA_LOG_WARNING(kUsd, "two lines\nof warning\n");
  UMBRA_LOG_INFO(kCore, "Rendering 1920x1080 on cpu0");
  UMBRA_LOG_DEBUG(kGpu, "device 0: RTX 5090 (sm_120)");

  EXPECT_EQ(capture.Text(),
            "fatal: cannot open 'scene.usda': No such file or directory\n"
            "error: unknown device 'gpu3'\n"
            "warning: two lines\n"
            "warning: of warning\n"
            "Rendering 1920x1080 on cpu0\n"
            "debug: gpu: device 0: RTX 5090 (sm_120)\n");
}

// -q shows errors only: warnings, info and debug are not even formatted.
TEST_F(LogOutputTest, QuietShowsErrorsOnly) {
  ASSERT_TRUE(ConfigureLogging(LogSettings(LogLevel::kError)).has_value());
  const StderrCapture capture;
  UMBRA_LOG_WARNING(kCore, "hidden");
  UMBRA_LOG_INFO(kCore, "hidden");
  UMBRA_LOG_ERROR(kCore, "shown");

  EXPECT_EQ(capture.Text(), "error: shown\n");
}

// A trace line starts with the local time to the microsecond and the
// source line it comes from, its message from column 40; a longer origin
// pushes its message right rather than being cut.
TEST_F(LogOutputTest, ATraceLineNamesItsTimeAndOrigin) {
  ASSERT_TRUE(ConfigureLogging(LogSettings(LogLevel::kTrace)).has_value());
  const StderrCapture capture;
  core::LogAt(LogLevel::kTrace, LogComponent::kGpu, "short",
              {.file = "src/a.cc", .line = 7});
  core::LogAt(LogLevel::kTrace, LogComponent::kGpu, "frame 12: 38.2 ms",
              {.file = "src/device/gpu/module.cc", .line = 161});

  // 15 columns of time, a space and 10 of origin, then spaces to 40.
  const std::regex line(
      R"(^\d\d:\d\d:\d\d\.\d{6} src/a\.cc:7 {14}trace: gpu: short\n)"
      R"(\d\d:\d\d:\d\d\.\d{6} src/device/gpu/module\.cc:161 )"
      R"(trace: gpu: frame 12: 38\.2 ms\n$)");
  EXPECT_TRUE(std::regex_match(capture.Text(), line)) << capture.Text();
}

// UMBRA_LOG enables debug per component, and its destination takes that
// component's debug and trace lines, appended to a file; the other
// levels stay on stderr.
TEST_F(LogOutputTest, UmbraLogSendsDebugToAFile) {
  const std::filesystem::path file =
      std::filesystem::temp_directory_path() /
      std::format("umbra_log_output_test_{}.log", getpid());
  std::filesystem::remove(file);
  const auto settings =
      ParseLogSettings(std::format("usd=debug,gpu=debug:{}", file.string()));
  ASSERT_TRUE(settings.has_value()) << settings.error().message();
  ASSERT_TRUE(ConfigureLogging(*settings).has_value());
  const StderrCapture capture;
  UMBRA_LOG_DEBUG(kGpu, "to the file");
  UMBRA_LOG_DEBUG(kUsd, "to stderr");
  UMBRA_LOG_DEBUG(kCore, "hidden");
  UMBRA_LOG_WARNING(kGpu, "still on stderr");

  EXPECT_EQ(capture.Text(),
            "debug: usd: to stderr\nwarning: still on stderr\n");
  std::ifstream written(file);
  const std::string text{std::istreambuf_iterator<char>(written), {}};
  EXPECT_EQ(text, "debug: gpu: to the file\n");
  std::filesystem::remove(file);
}

// UMBRA_LOG names debug and trace only, the components umbra knows, and
// destinations that are a descriptor from 2 to 9 or an absolute path; it
// is refused otherwise, quoting the bad entry.
TEST(ParseLogSettingsTest, RefusesWhatItDoesNotKnow) {
  for (const auto& [spec, reason] :
       {std::pair{"info", "levels are debug and trace"},
        std::pair{"gpus=debug", "components are core, gpu, usd"},
        std::pair{"debug:log.txt", "destinations are a file descriptor"}}) {
    const auto settings = ParseLogSettings(spec);
    ASSERT_FALSE(settings.has_value()) << spec;
    EXPECT_EQ(settings.error().code(), ErrorCode::kInvalidArgument);
    EXPECT_TRUE(settings.error().message().contains(
        std::format("invalid log filter entry '{}': {}", spec, reason)))
        << settings.error().message();
  }
  const auto empty = ParseLogSettings(",,");
  ASSERT_TRUE(empty.has_value());
  EXPECT_EQ(empty->filter().threshold(LogComponent::kCore), LogLevel::kInfo);
}

// A destination that cannot be opened fails the configuration, and the
// log keeps the settings it had.
TEST_F(LogOutputTest, AFileThatCannotBeOpenedChangesNothing) {
  const auto settings = ParseLogSettings("debug:/nonexistent/dir/x.log");
  ASSERT_TRUE(settings.has_value());
  const auto configured = ConfigureLogging(*settings);
  ASSERT_FALSE(configured.has_value());
  EXPECT_EQ(configured.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(configured.error().message().contains(
      "cannot open the log file '/nonexistent/dir/x.log'"))
      << configured.error().message();
  EXPECT_FALSE(core::IsLogEnabled(LogComponent::kCore, LogLevel::kDebug));
}

}  // namespace
}  // namespace umbra::umbra
