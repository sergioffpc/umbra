// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the frames that `umbra stats` names to look at
// (apps/umbra/stats_findings.h). The tests check that:
// - a black product, a device that sat the frame out, and dropped samples each
//   make a finding, and a frame's findings share one line;
// - a frame whose every product with a count is black says only "black";
// - a product with fewer than 1% of its pixels lit is almost black, and never
//   black too;
// - a product 2 times brighter or darker than in both its neighbors jumps, and
//   the first and last frames, a frame next to a missing one and a report with
//   no mean are never judged;
// - when most frames drop samples, only the frames at 10 times the median are
//   named for it;
// - a device is named with its host when the frame has several render nodes;
// - a report with no count of lit pixels is never black;
// - a run with no finding shows "none", and a run with many names the first 20
//   and counts the rest;
// - the JSON holds one entry per finding.
//
// The reports hold only the members that the findings read.

#include "stats_findings.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "stats_fields.h"
#include "stats_files.h"
#include "umbra/base/bridge/json/json.h"

namespace umbra::umbra {
namespace {

using ::umbra::base::bridge::json::Value;
using ::umbra::stats::AddFramesToLookAt;
using ::umbra::stats::FindingsOf;
using ::umbra::stats::FindingsText;
using ::umbra::stats::FrameFile;
using ::umbra::stats::Lines;
using ::umbra::stats::MarkStyle;
using ::umbra::stats::RunFiguresOf;
using ::umbra::stats::Surroundings;
using ::umbra::stats::SurroundingsOf;

// A product of 100 pixels, `lit` of them lit ("null" for no count).
std::string Product(std::string_view file, std::string_view lit) {
  return std::format(R"({{"file":"{}","pixels":100,"lit_pixels":{}}})", file,
                     lit);
}

// A product of `pixels` pixels, `lit` of them lit, whose color has the mean
// luminance `luminance` ("null" for none).
std::string Measured(std::string_view file, int pixels, int lit,
                     std::string_view luminance) {
  return std::format(
      R"({{"file":"{}","pixels":{},"lit_pixels":{},"mean_luminance":{}}})",
      file, pixels, lit, luminance);
}

// A device of a render node: its name, its fit and the samples it dropped.
std::string Device(std::string_view name, std::string_view fit,
                   int dropped = 0) {
  return std::format(
      R"({{"name":"{}","kind":"cpu","fit":"{}","dropped_samples":{}}})", name,
      fit, dropped);
}

// A render node on `host` with `devices`, joined by commas.
std::string Node(std::string_view host, std::string_view devices) {
  return std::format(R"({{"number":1,"host":"{}","devices":[{}]}})", host,
                     devices);
}

// The report of frame `frame` with `products` and `nodes`, each joined by
// commas.
Value Report(int frame, std::string_view products, std::string_view nodes) {
  auto parsed = base::bridge::json::Parse(
      std::format(R"({{"frame":{},"products":[{}],"render_nodes":[{}]}})",
                  frame, products, nodes));
  EXPECT_TRUE(parsed.has_value()) << parsed.error().message();
  return parsed.has_value() ? std::move(*parsed) : Value();
}

// A frame with nothing to find: one lit product, one device that fits.
Value Clean(int frame) {
  return Report(frame, Product("beauty.exr", "40"),
                Node("render-01", Device("cpu0", "fits")));
}

// The frames of `reports`, as `umbra stats` reads them.
std::vector<FrameFile> Frames(std::vector<Value> reports) {
  std::vector<FrameFile> frames;
  for (Value& report : reports) {
    frames.push_back({.path = {}, .report = std::move(report)});
  }
  return frames;
}

// The section of `reports`, as AddFramesToLookAt lays it out.
std::string Section(std::vector<Value> reports) {
  const std::vector<FrameFile> frames = Frames(std::move(reports));
  Lines lines(MarkStyle::kNone);
  AddFramesToLookAt(lines, frames);
  return lines.Take();
}

// The report of frame `frame` whose beauty has the mean luminance `luminance`,
// with one device that fits.
Value Lit(int frame, std::string_view luminance) {
  return Report(frame, Measured("beauty.exr", 100, 40, luminance),
                Node("render-01", Device("cpu0", "fits")));
}

// The frames `numbers`, whose beauties have the mean luminances `luminances`.
std::vector<FrameFile> LitFrames(
    const std::vector<int>& numbers,
    const std::vector<std::string_view>& luminances) {
  std::vector<Value> reports;
  for (std::size_t index = 0; index < numbers.size(); ++index) {
    reports.push_back(Lit(numbers.at(index), luminances.at(index)));
  }
  return Frames(std::move(reports));
}

// The findings of frame `index` of `frames`, as the section of `frames` writes
// them.
std::string FindingsAt(const std::vector<FrameFile>& frames,
                       std::size_t index) {
  return FindingsText(frames.at(index).report,
                      SurroundingsOf(frames, index, RunFiguresOf(frames)));
}

TEST(StatsFindingsTest, AFrameWithNothingToFindHasNoFinding) {
  EXPECT_EQ(FindingsText(Clean(1), {}), "");
  EXPECT_TRUE(FindingsOf(Clean(1), {}).empty());
}

// One of two products is black, so the line names it.
TEST(StatsFindingsTest, ABlackProductIsNamed) {
  const Value report =
      Report(47, Product("beauty.exr", "0") + "," + Product("key.exr", "12"),
             Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report, {}), "black in beauty.exr");
}

// The aux has no color, so it has no count, and the black beauty is every
// product that has one.
TEST(StatsFindingsTest, AFrameWhoseEveryCountedProductIsBlackSaysOnlyBlack) {
  const Value report =
      Report(47, Product("beauty.exr", "0") + "," + Product("aux.exr", "null"),
             Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report, {}), "black");
}

// A product with no "lit_pixels", or a null one, is never black.
TEST(StatsFindingsTest, AReportWithNoCountIsNeverBlack) {
  const Value report = Report(
      3, R"({"file":"beauty.exr","pixels":100},)" + Product("aux.exr", "null"),
      Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report, {}), "");
}

// The dropped samples are summed over the devices, and the line names the one
// that dropped the most. A device that sat out comes before them.
TEST(StatsFindingsTest, AFrameHoldsAllItsFindingsOnOneLine) {
  const Value report =
      Report(113, Product("beauty.exr", "40"),
             Node("render-01", Device("gpu0", "sat_out") + "," +
                                   Device("cpu0", "fits", 20) + "," +
                                   Device("cpu1", "fits", 10)));
  EXPECT_EQ(FindingsText(report, {}),
            "gpu0 sat out; 30 samples dropped as NaN or infinite (most on "
            "cpu0)");
}

TEST(StatsFindingsTest, ADeviceIsNamedWithItsHostAmongSeveralRenderNodes) {
  const Value report =
      Report(112, Product("beauty.exr", "40"),
             Node("render-01", Device("gpu0", "fits", 4)) + "," +
                 Node("render-02", Device("gpu0", "fits", 1200)));
  EXPECT_EQ(FindingsText(report, {}),
            "1,204 samples dropped as NaN or infinite (most on render-02 "
            "gpu0)");
}

TEST(StatsFindingsTest, TheJsonHoldsOneEntryPerFinding) {
  const Value report =
      Report(113, Product("beauty.exr", "0"),
             Node("render-01", Device("gpu0", "sat_out") + "," +
                                   Device("cpu0", "fits", 20) + "," +
                                   Device("cpu1", "fits", 10)));
  const auto written = base::bridge::json::Serialize(FindingsOf(report, {}));
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(*written,
            R"([{"kind":"black","product":"beauty.exr"},)"
            R"({"kind":"sat_out","host":"render-01","device":"gpu0"},)"
            R"({"kind":"dropped_samples","samples":30,)"
            R"("most":{"host":"render-01","device":"cpu0","samples":20}}])");
}

TEST(StatsFindingsTest, ARunWithNoFindingShowsNone) {
  EXPECT_EQ(Section({Clean(1), Clean(2)}), "  frames to look at: none\n");
}

// Each frame with a finding has a line, in the order of the frames, with the
// findings lined up.
TEST(StatsFindingsTest, ARunNamesItsFramesToLookAtInOrder) {
  std::vector<Value> reports;
  reports.push_back(Clean(1));
  reports.push_back(Report(47, Product("beauty.exr", "0"),
                           Node("render-01", Device("cpu0", "fits"))));
  reports.push_back(Report(112, Product("beauty.exr", "40"),
                           Node("render-01", Device("cpu0", "fits", 9))));
  reports.push_back(Report(113, Product("beauty.exr", "40"),
                           Node("render-01", Device("cpu0", "sat_out"))));
  EXPECT_EQ(Section(std::move(reports)),
            "  frames to look at: 3 of 4\n"
            "    frame 47    black\n"
            "    frame 112   9 samples dropped as NaN or infinite (most on "
            "cpu0)\n"
            "    frame 113   cpu0 sat out\n");
}

TEST(StatsFindingsTest, ARunNamesTheFirst20FramesAndCountsTheRest) {
  std::vector<Value> reports;
  for (int frame = 1; frame <= 23; ++frame) {
    reports.push_back(Report(frame, Product("beauty.exr", "0"),
                             Node("render-01", Device("cpu0", "fits"))));
  }
  const std::string text = Section(std::move(reports));
  EXPECT_TRUE(text.starts_with("  frames to look at: 23 of 23\n")) << text;
  EXPECT_NE(text.find("    frame 20   black\n"), std::string::npos) << text;
  EXPECT_EQ(text.find("frame 21"), std::string::npos) << text;
  EXPECT_TRUE(text.ends_with("    and 3 more frames\n")) << text;
}

// 9 of 1000 pixels are lit, 0.9%: the beauty is almost black. The key, with 1%
// lit, is not.
TEST(StatsFindingsTest, AProductWithUnder1PercentOfItsPixelsLitIsAlmostBlack) {
  const Value report = Report(47,
                              Measured("beauty.exr", 1000, 9, "0.001") + "," +
                                  Measured("key.exr", 1000, 10, "0.001"),
                              Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report, {}),
            "almost black in beauty.exr (0.9% of pixels lit)");
}

// A product with no pixel lit is black, and not almost black too.
TEST(StatsFindingsTest, ABlackProductIsNotAlsoAlmostBlack) {
  const Value report = Report(47,
                              Measured("beauty.exr", 1000, 0, "0.0") + "," +
                                  Measured("key.exr", 1000, 9, "0.001"),
                              Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report, {}),
            "black in beauty.exr; almost black in key.exr (0.9% of pixels "
            "lit)");
}

TEST(StatsFindingsTest, AFrameWhoseEveryCountedProductIsAlmostBlackSaysOnlyIt) {
  const Value report = Report(47, Measured("beauty.exr", 100000, 3, "0.0001"),
                              Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report, {}), "almost black");
}

// A share of lit pixels too small to show with one decimal is said to be under
// 0.1%.
TEST(StatsFindingsTest, ATinyShareOfLitPixelsIsUnderATenthOfAPercent) {
  const Value report = Report(47,
                              Measured("beauty.exr", 100000, 3, "0.0001") +
                                  "," + Measured("key.exr", 100, 40, "0.2"),
                              Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report, {}),
            "almost black in beauty.exr (under 0.1% of pixels lit)");
}

// Frame 3 is 2.5 times as bright as both its neighbors, and frame 4 is lit as
// they are.
TEST(StatsFindingsTest, AProductBrighterThanBothItsNeighborsJumps) {
  const std::vector<int> numbers = {1, 2, 3, 4, 5};
  const std::vector<std::string_view> means = {"0.2", "0.2", "0.5", "0.2",
                                               "0.2"};
  const std::vector<FrameFile> frames = LitFrames(numbers, means);
  EXPECT_EQ(FindingsAt(frames, 2),
            "2.5× brighter than its neighbors in beauty.exr");
  EXPECT_EQ(FindingsAt(frames, 1), "");
  EXPECT_EQ(FindingsAt(frames, 3), "");
}

// The factor is the smaller of the two: 0.2 / 0.05 is 4 and 0.4 / 0.05 is 8.
TEST(StatsFindingsTest, AProductDarkerThanBothItsNeighborsJumps) {
  const std::vector<int> numbers = {1, 2, 3};
  const std::vector<std::string_view> means = {"0.2", "0.05", "0.4"};
  const std::vector<FrameFile> frames = LitFrames(numbers, means);
  EXPECT_EQ(FindingsAt(frames, 1),
            "4.0× darker than its neighbors in beauty.exr");
}

// Frame 3 is twice as bright as frame 2, and as bright as frame 4: a change
// that lasts, as at a cut, is no jump.
TEST(StatsFindingsTest, AProductThatDiffersFromOneNeighborOnlyDoesNotJump) {
  const std::vector<int> numbers = {1, 2, 3, 4, 5};
  const std::vector<std::string_view> means = {"0.2", "0.2", "0.4", "0.4",
                                               "0.4"};
  const std::vector<FrameFile> frames = LitFrames(numbers, means);
  EXPECT_EQ(FindingsAt(frames, 2), "");
  EXPECT_EQ(FindingsAt(frames, 3), "");
}

// 1.95 times as bright as both neighbors is under the factor of 2.
TEST(StatsFindingsTest, AProductUnderTwiceAsBrightDoesNotJump) {
  const std::vector<int> numbers = {1, 2, 3};
  const std::vector<std::string_view> means = {"0.2", "0.39", "0.2"};
  EXPECT_EQ(FindingsAt(LitFrames(numbers, means), 1), "");
}

// Exactly 2 times as bright as both neighbors is a jump: the factor is the
// least that counts.
TEST(StatsFindingsTest, AProductTwiceAsBrightJumps) {
  const std::vector<int> numbers = {1, 2, 3};
  const std::vector<std::string_view> means = {"0.25", "0.5", "0.25"};
  EXPECT_EQ(FindingsAt(LitFrames(numbers, means), 1),
            "2.0× brighter than its neighbors in beauty.exr");
}

// A frame whose own mean is 0, or missing, is never judged for a jump.
TEST(StatsFindingsTest, AFrameWithNoMeanOfItsOwnNeverJumps) {
  const std::vector<int> numbers = {1, 2, 3, 4, 5};
  const std::vector<std::string_view> means = {"0.4", "0.0", "0.4", "null",
                                               "0.4"};
  const std::vector<FrameFile> frames = LitFrames(numbers, means);
  EXPECT_EQ(FindingsAt(frames, 1), "");
  EXPECT_EQ(FindingsAt(frames, 3), "");
}

// The first and the last frame have one neighbor each, and are never judged.
TEST(StatsFindingsTest, TheFirstAndLastFramesNeverJump) {
  const std::vector<int> numbers = {1, 2, 3};
  const std::vector<std::string_view> means = {"0.8", "0.2", "0.8"};
  const std::vector<FrameFile> frames = LitFrames(numbers, means);
  EXPECT_EQ(FindingsAt(frames, 0), "");
  EXPECT_EQ(FindingsAt(frames, 2), "");
}

// The run steps by 1, and frame 4 is missing, so frame 3 and frame 5 each lack
// a neighbor. A run that steps by 2 has no frame missing.
TEST(StatsFindingsTest, AFrameNextToAMissingOneNeverJumps) {
  const std::vector<int> missing = {1, 2, 3, 5, 6};
  const std::vector<std::string_view> means = {"0.2", "0.2", "0.8", "0.2",
                                               "0.2"};
  EXPECT_EQ(FindingsAt(LitFrames(missing, means), 2), "");
  const std::vector<int> stepping = {1, 3, 5};
  const std::vector<std::string_view> steps = {"0.2", "0.8", "0.2"};
  EXPECT_EQ(FindingsAt(LitFrames(stepping, steps), 1),
            "4.0× brighter than its neighbors in beauty.exr");
}

// A neighbor with a mean of 0 or none, as from a run before the mean was
// measured, judges nothing.
TEST(StatsFindingsTest, ANeighborWithNoMeanJudgesNothing) {
  const std::vector<int> numbers = {1, 2, 3, 4, 5};
  const std::vector<std::string_view> means = {"0.2", "null", "0.8", "0.0",
                                               "0.8"};
  const std::vector<FrameFile> frames = LitFrames(numbers, means);
  EXPECT_EQ(FindingsAt(frames, 2), "");
  EXPECT_EQ(FindingsAt(frames, 3), "");
}

// A frame shown alone has no neighbors, and no run to take a median of.
TEST(StatsFindingsTest, AFrameAloneIsJudgedWithoutNeighbors) {
  EXPECT_EQ(FindingsText(Lit(3, "0.8"), Surroundings{}), "");
}

// The report of frame `frame`, whose device dropped `dropped` samples.
Value Dropping(int frame, int dropped) {
  return Report(frame, Product("beauty.exr", "40"),
                Node("render-01", Device("cpu0", "fits", dropped)));
}

// The median is the lower of the two middle counts of an even number of frames,
// so that a run of a frame that drops and one that does not has a median of 0.
TEST(StatsFindingsTest, TheMedianOfDroppedSamplesIsTheLowerMiddle) {
  EXPECT_EQ(
      RunFiguresOf(Frames({Dropping(1, 0), Dropping(2, 5)})).dropped_median,
      0U);
  EXPECT_EQ(RunFiguresOf(Frames({Dropping(1, 12), Dropping(2, 30),
                                 Dropping(3, 12), Dropping(4, 500)}))
                .dropped_median,
            12U);
}

// Most frames drop about 12 samples. Only frame 4, at 10 times that and more,
// is named for it, and a line opens the section with the median.
TEST(StatsFindingsTest, WhenMostFramesDropSamplesOnlyTheFarOnesAreNamed) {
  std::vector<Value> reports;
  reports.push_back(Dropping(1, 12));
  reports.push_back(Dropping(2, 119));
  reports.push_back(Dropping(3, 12));
  reports.push_back(Dropping(4, 120));
  reports.push_back(Dropping(5, 9));
  EXPECT_EQ(Section(std::move(reports)),
            "  frames to look at: 1 of 5\n"
            "    most frames drop samples: median 12 per frame\n"
            "    frame 4   120 samples dropped as NaN or infinite (most on "
            "cpu0)\n");
}

// The line of the median shows even when no frame is far above it.
TEST(StatsFindingsTest, TheMedianShowsWhenNoFrameIsFarAboveIt) {
  std::vector<Value> reports;
  reports.push_back(Dropping(1, 12));
  reports.push_back(Dropping(2, 14));
  EXPECT_EQ(Section(std::move(reports)),
            "  frames to look at: none\n"
            "    most frames drop samples: median 12 per frame\n");
}

TEST(StatsFindingsTest, TheJsonHoldsTheFindingsWithAThreshold) {
  const std::vector<int> numbers = {1, 2, 3};
  const std::vector<std::string_view> means = {"0.25", "1.0", "0.25"};
  std::vector<FrameFile> frames = LitFrames(numbers, means);
  frames.at(1).report = Report(2,
                               Measured("beauty.exr", 100, 40, "1.0") + "," +
                                   Measured("key.exr", 1000, 3, "0.001"),
                               Node("render-01", Device("cpu0", "fits")));
  const auto written = base::bridge::json::Serialize(FindingsOf(
      frames.at(1).report, SurroundingsOf(frames, 1, RunFiguresOf(frames))));
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(*written, R"([{"kind":"almost_black","product":"key.exr",)"
                      R"("lit_fraction":0.003},)"
                      R"({"kind":"brightness_jump","product":"beauty.exr",)"
                      R"("direction":"brighter","factor":4.0}])");
}

}  // namespace
}  // namespace umbra::umbra
