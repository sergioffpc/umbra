// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the file of figures that `umbra denoise` writes,
// include/umbra/denoise/denoise_stats.h. The module is right when:
// - after a command, the file holds one entry per product and frame denoised,
//   in the order of the products and of their frames, the default time first,
//   and every field reads back;
// - a second command over other frames keeps the first command's entries, and
//   one over the same frames replaces them;
// - a frame that the command took and that has no layer, because its file
//   changed or was gone, loses its entry;
// - a file that changes between the read and the replace is read again, and
//   both commands' entries are kept;
// - a settings' directory without the file has no figures, and no error;
// - a file of another schema, a file that is not JSON, and an entry that lacks
//   a field are refused, naming the file and the field;
// - a file that cannot be written fails with kUnavailable, and leaves no
//   temporary file.

#include "umbra/denoise/denoise_stats.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../coordinator/checkpoint/scratch_directory.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/denoise/denoise.h"
#include "umbra/denoise/denoise_plan.h"

namespace umbra::denoise {
namespace {

using ::umbra::base::core::ErrorCode;
using ::umbra::base::quantity::TimeCode;
using ::umbra::contract::metric::DeviceKind;
using ::umbra::coordinator::checkpoint::ScratchDirectory;
using Seconds = std::chrono::duration<double>;

// The result of frame `frame` of `product`, which ended as `outcome` after
// `seconds`. None is the frame of the default time.
FrameResult ResultOf(std::string product, std::optional<double> frame,
                     FrameOutcome outcome = FrameOutcome::kDenoised,
                     double seconds = 2.5) {
  return {
      .product = std::move(product),
      .time_code =
          frame.transform([](double value) { return TimeCode(value); }),
      .state = FrameState::kFinished,
      .outcome = outcome,
      .device = DeviceKind::kCpu,
      .time = Seconds(seconds),
  };
}

// The product and the time code of each of `frames`, as "<product>@<frame>",
// "default" for the default time.
std::vector<std::string> KeysOf(const std::vector<DenoisedFrame>& frames) {
  std::vector<std::string> keys;
  for (const DenoisedFrame& frame : frames) {
    keys.push_back(frame.product + "@" +
                   (frame.time_code.has_value()
                        ? std::format("{}", *frame.time_code)
                        : std::string("default")));
  }
  return keys;
}

// The entries of the file of `settings`, which must be there and be read.
std::vector<DenoisedFrame> Read(const std::filesystem::path& settings) {
  auto read = ReadDenoiseStats(settings);
  EXPECT_TRUE(read.has_value()) << read.error().message();
  if (!read.has_value() || !read->has_value()) {
    ADD_FAILURE() << "there is no file of figures";
    return {};
  }
  return **read;
}

// Joins `results` into the file of `settings`, which must succeed.
void Update(const std::filesystem::path& settings,
            const std::vector<FrameResult>& results) {
  const auto updated = UpdateDenoiseStats(
      {.settings = settings, .results = results, .before_check = {}});
  ASSERT_TRUE(updated.has_value()) << updated.error().message();
}

// Writes `text` into the file of `settings`.
void WriteFile(const std::filesystem::path& settings, std::string_view text) {
  std::ofstream(settings / kDenoiseStatsFile) << text;
}

// The names of the files in `directory`.
std::vector<std::string> FilesIn(const std::filesystem::path& directory) {
  std::vector<std::string> names;
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    names.push_back(entry.path().filename().string());
  }
  return names;
}

// A command writes one entry per product and frame that it denoised, in the
// order of the products and of their frames, the default time first. Every
// field reads back, a fractional frame and one not finished included.
TEST(DenoiseStatsTest, WritesOneEntryPerProductAndFrameDenoised) {
  const ScratchDirectory settings;
  std::vector<FrameResult> results = {
      ResultOf("/Render/beauty", 2.0), ResultOf("/Render/beauty", 1.0),
      ResultOf("/Render/albedo", 12.5), ResultOf("/Render/beauty", {})};
  results.at(2).state = FrameState::kUnfinished;
  results.at(2).device = DeviceKind::kGpu;
  results.at(2).time = Seconds(0.75);

  Update(settings.path(), results);
  const std::vector<DenoisedFrame> read = Read(settings.path());

  EXPECT_EQ(KeysOf(read), (std::vector<std::string>{
                              "/Render/albedo@12.5", "/Render/beauty@default",
                              "/Render/beauty@1", "/Render/beauty@2"}));
  ASSERT_EQ(read.size(), 4U);
  EXPECT_EQ(read.at(0).device, DeviceKind::kGpu);
  EXPECT_EQ(read.at(0).time, Seconds(0.75));
  EXPECT_EQ(read.at(0).state, FrameState::kUnfinished);
  EXPECT_EQ(read.at(2).device, DeviceKind::kCpu);
  EXPECT_EQ(read.at(2).time, Seconds(2.5));
  EXPECT_EQ(read.at(2).state, FrameState::kFinished);
  EXPECT_EQ(FilesIn(settings.path()),
            std::vector<std::string>{std::string(kDenoiseStatsFile)});
}

// The file holds the schema, and each entry its fields by name, the default
// time as null.
TEST(DenoiseStatsTest, WritesTheSchemaAndTheFields) {
  const ScratchDirectory settings;

  Update(settings.path(), {ResultOf("/Render/beauty", {})});
  std::ifstream file(settings.path() / kDenoiseStatsFile);
  const std::string text((std::istreambuf_iterator<char>(file)), {});

  EXPECT_EQ(text, R"({"schema":1,"frames":[{"product":"/Render/beauty",)"
                  R"("frame":null,"device":"cpu","seconds":2.5,)"
                  R"("unfinished":false}]})"
                  "\n");
}

// A second command over other frames keeps the first command's entries. One
// over a frame that is there replaces its entry.
TEST(DenoiseStatsTest, ASecondCommandKeepsTheEntriesOfTheFirst) {
  const ScratchDirectory settings;
  Update(settings.path(),
         {ResultOf("/Render/beauty", 1.0), ResultOf("/Render/beauty", 2.0)});

  Update(settings.path(),
         {ResultOf("/Render/beauty", 2.0, FrameOutcome::kDenoised, 9.0),
          ResultOf("/Render/beauty", 3.0)});
  const std::vector<DenoisedFrame> read = Read(settings.path());

  EXPECT_EQ(KeysOf(read),
            (std::vector<std::string>{"/Render/beauty@1", "/Render/beauty@2",
                                      "/Render/beauty@3"}));
  ASSERT_EQ(read.size(), 3U);
  EXPECT_EQ(read.at(1).time, Seconds(9.0));
}

// A frame that the command took and that has no layer loses its entry: its
// file changed, as when a render wrote it again, or it was gone.
TEST(DenoiseStatsTest, AFrameTakenWithoutTheLayerLosesItsEntry) {
  const ScratchDirectory settings;
  Update(settings.path(),
         {ResultOf("/Render/beauty", 1.0), ResultOf("/Render/beauty", 2.0),
          ResultOf("/Render/beauty", 3.0)});

  Update(settings.path(),
         {ResultOf("/Render/beauty", 1.0, FrameOutcome::kChanged),
          ResultOf("/Render/beauty", 2.0, FrameOutcome::kNotFound)});

  EXPECT_EQ(KeysOf(Read(settings.path())),
            std::vector<std::string>{"/Render/beauty@3"});
}

// Another command writes the file after this one read it, and before the
// replace. This one reads the file again, and both commands' entries are kept.
TEST(DenoiseStatsTest, AFileThatChangesBeforeTheReplaceIsReadAgain) {
  const ScratchDirectory settings;
  Update(settings.path(), {ResultOf("/Render/beauty", 1.0)});
  const std::vector<FrameResult> other = {ResultOf("/Render/beauty", 2.0)};
  const std::vector<FrameResult> mine = {ResultOf("/Render/beauty", 3.0)};
  int checks = 0;

  const auto updated = UpdateDenoiseStats({
      .settings = settings.path(),
      .results = mine,
      .before_check =
          [&] {
            if (checks++ == 0) {
              Update(settings.path(), other);
            }
          },
  });

  ASSERT_TRUE(updated.has_value()) << updated.error().message();
  EXPECT_EQ(checks, 2);
  EXPECT_EQ(KeysOf(Read(settings.path())),
            (std::vector<std::string>{"/Render/beauty@1", "/Render/beauty@2",
                                      "/Render/beauty@3"}));
  EXPECT_EQ(FilesIn(settings.path()),
            std::vector<std::string>{std::string(kDenoiseStatsFile)});
}

// A file that changes before every replace ends the update with an error, and
// leaves no temporary file.
TEST(DenoiseStatsTest, AFileThatKeepsChangingFails) {
  const ScratchDirectory settings;
  const std::vector<FrameResult> mine = {ResultOf("/Render/beauty", 1.0)};
  int checks = 0;

  const auto updated = UpdateDenoiseStats({
      .settings = settings.path(),
      .results = mine,
      .before_check =
          [&] {
            // Each text is another, and still JSON: spaces may follow it.
            WriteFile(settings.path(),
                      R"({"schema":1,"frames":[]})" +
                          std::string(static_cast<std::size_t>(checks), ' '));
            ++checks;
          },
  });

  ASSERT_FALSE(updated.has_value());
  EXPECT_EQ(updated.error().code(), ErrorCode::kUnavailable);
  EXPECT_EQ(checks, 16);
  EXPECT_EQ(FilesIn(settings.path()),
            std::vector<std::string>{std::string(kDenoiseStatsFile)});
}

// A settings' directory without the file has no figures, and no error.
TEST(DenoiseStatsTest, ADirectoryWithoutTheFileHasNoFigures) {
  const ScratchDirectory settings;

  const auto read = ReadDenoiseStats(settings.path());

  ASSERT_TRUE(read.has_value()) << read.error().message();
  EXPECT_FALSE(read->has_value());
}

// A file of another schema, one that is not JSON, and one whose entry lacks a
// field are refused, naming the file, and the field of an entry.
TEST(DenoiseStatsTest, RefusesAFileThatUmbraDidNotWrite) {
  const ScratchDirectory settings;
  const auto refusal = [&settings](std::string_view text) {
    WriteFile(settings.path(), text);
    const auto read = ReadDenoiseStats(settings.path());
    EXPECT_FALSE(read.has_value()) << text;
    if (read.has_value()) {
      return std::string();
    }
    EXPECT_EQ(read.error().code(), ErrorCode::kInvalidArgument);
    EXPECT_TRUE(read.error().message().contains(kDenoiseStatsFile))
        << read.error().message();
    return std::string(read.error().message());
  };

  EXPECT_TRUE(refusal(R"({"schema":2,"frames":[]})").contains("schema 1"));
  EXPECT_TRUE(refusal("not JSON").contains("is not JSON"));
  EXPECT_TRUE(refusal(R"({"schema":1,"frames":[{"product":"/Render/beauty",)"
                      R"("frame":1,"device":"cpu","unfinished":false}]})")
                  .contains("'seconds'"));
  EXPECT_TRUE(refusal(R"({"schema":1,"frames":[{"product":"/Render/beauty",)"
                      R"("frame":1,"device":"tpu","seconds":1,)"
                      R"("unfinished":false}]})")
                  .contains("'device'"));
}

// A settings' directory that does not exist cannot hold the file.
TEST(DenoiseStatsTest, AFileThatCannotBeWrittenFails) {
  const ScratchDirectory scratch;
  const std::vector<FrameResult> results = {ResultOf("/Render/beauty", 1.0)};

  const auto updated = UpdateDenoiseStats({.settings = scratch.path() / "gone",
                                           .results = results,
                                           .before_check = {}});

  ASSERT_FALSE(updated.has_value());
  EXPECT_EQ(updated.error().code(), ErrorCode::kUnavailable);
  EXPECT_TRUE(FilesIn(scratch.path()).empty());
}

}  // namespace
}  // namespace umbra::denoise
