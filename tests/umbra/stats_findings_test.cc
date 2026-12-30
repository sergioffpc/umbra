// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the frames that `umbra stats` names to look at
// (apps/umbra/stats_findings.h). The tests check that:
// - a black product, a device that sat the frame out, and dropped samples each
//   make a finding, and a frame's findings share one line;
// - a frame whose every product with a count is black says only "black";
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

// A product of 100 pixels, `lit` of them lit ("null" for no count).
std::string Product(std::string_view file, std::string_view lit) {
  return std::format(R"({{"file":"{}","pixels":100,"lit_pixels":{}}})", file,
                     lit);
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

// The section of `reports`, as AddFramesToLookAt lays it out.
std::string Section(std::vector<Value> reports) {
  std::vector<FrameFile> frames;
  for (Value& report : reports) {
    frames.push_back({.path = {}, .report = std::move(report)});
  }
  Lines lines(MarkStyle::kNone);
  AddFramesToLookAt(lines, frames);
  return lines.Take();
}

TEST(StatsFindingsTest, AFrameWithNothingToFindHasNoFinding) {
  EXPECT_EQ(FindingsText(Clean(1)), "");
  EXPECT_TRUE(FindingsOf(Clean(1)).empty());
}

// One of two products is black, so the line names it.
TEST(StatsFindingsTest, ABlackProductIsNamed) {
  const Value report =
      Report(47, Product("beauty.exr", "0") + "," + Product("key.exr", "12"),
             Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report), "black in beauty.exr");
}

// The aux has no color, so it has no count, and the black beauty is every
// product that has one.
TEST(StatsFindingsTest, AFrameWhoseEveryCountedProductIsBlackSaysOnlyBlack) {
  const Value report =
      Report(47, Product("beauty.exr", "0") + "," + Product("aux.exr", "null"),
             Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report), "black");
}

// A product with no "lit_pixels", or a null one, is never black.
TEST(StatsFindingsTest, AReportWithNoCountIsNeverBlack) {
  const Value report = Report(
      3, R"({"file":"beauty.exr","pixels":100},)" + Product("aux.exr", "null"),
      Node("render-01", Device("cpu0", "fits")));
  EXPECT_EQ(FindingsText(report), "");
}

// The dropped samples are summed over the devices, and the line names the one
// that dropped the most. A device that sat out comes before them.
TEST(StatsFindingsTest, AFrameHoldsAllItsFindingsOnOneLine) {
  const Value report =
      Report(113, Product("beauty.exr", "40"),
             Node("render-01", Device("gpu0", "sat_out") + "," +
                                   Device("cpu0", "fits", 20) + "," +
                                   Device("cpu1", "fits", 10)));
  EXPECT_EQ(FindingsText(report),
            "gpu0 sat out; 30 samples dropped as NaN or infinite (most on "
            "cpu0)");
}

TEST(StatsFindingsTest, ADeviceIsNamedWithItsHostAmongSeveralRenderNodes) {
  const Value report =
      Report(112, Product("beauty.exr", "40"),
             Node("render-01", Device("gpu0", "fits", 4)) + "," +
                 Node("render-02", Device("gpu0", "fits", 1200)));
  EXPECT_EQ(FindingsText(report),
            "1,204 samples dropped as NaN or infinite (most on render-02 "
            "gpu0)");
}

TEST(StatsFindingsTest, TheJsonHoldsOneEntryPerFinding) {
  const Value report =
      Report(113, Product("beauty.exr", "0"),
             Node("render-01", Device("gpu0", "sat_out") + "," +
                                   Device("cpu0", "fits", 20) + "," +
                                   Device("cpu1", "fits", 10)));
  const auto written = base::bridge::json::Serialize(FindingsOf(report));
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

}  // namespace
}  // namespace umbra::umbra
