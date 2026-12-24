// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the JSON objects of the frame statistics and of a hint
// (include/umbra/contract/metric/report_json.h).
//
// A script reads these objects by the names of their fields. So the tests
// compare the text itself. The objects are right when three things hold:
// - each figure stands under its own name, in its unit;
// - a figure that umbra could not measure is null, and one that it measured as
//   none is 0;
// - a load, a write and a checkpoint give their IO under the same names.

#include "umbra/contract/metric/report_json.h"

#include <gtest/gtest.h>

#include <expected>
#include <string>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/metric/hints.h"

namespace umbra::contract::metric {
namespace {

// `value` as compact JSON. The test fails when it cannot be written.
std::string Text(const base::bridge::json::Value& value) {
  const std::expected<std::string, base::core::Error> text =
      base::bridge::json::Serialize(value);
  EXPECT_TRUE(text.has_value()) << text.error().message();
  return text.value_or(std::string());
}

// A device's commit gives its held bytes, then each kind of them, every
// kind named for its unit.
TEST(ReportJsonTest, ADeviceCommitGivesItsHeldBytesByKind) {
  DeviceCommitStatistics commit{.name = "cpu0", .figures = {}, .fit = {}};
  commit.figures.held_bytes = base::quantity::Bytes(1600);
  commit.figures.held_by_kind.at(MemoryKind::kPoints) =
      base::quantity::Bytes(1000);
  commit.figures.held_by_kind.at(MemoryKind::kStructures) =
      base::quantity::Bytes(500);
  commit.figures.held_by_kind.at(MemoryKind::kPaths) =
      base::quantity::Bytes(100);
  const std::string text = Text(DeviceCommitOf(commit));
  EXPECT_NE(text.find(R"("held_bytes":1600,"held_by_kind":{)"
                      R"("points_bytes":1000,"indices_bytes":0,)"
                      R"("primvars_bytes":0,"instances_bytes":0,)"
                      R"("materials_bytes":0,"lights_bytes":0,)"
                      R"("cameras_bytes":0,"textures_bytes":0,)"
                      R"("structures_bytes":500,"films_bytes":0,)"
                      R"("paths_bytes":100},"copied_bytes":0,)"),
            std::string::npos)
      << text;
}

// A load gives the bytes read and written over the machine's network mounts,
// apart from those of the disk. The case reads 4 KiB from the disk and 1.2 GiB
// from a server.
TEST(ReportJsonTest, ALoadGivesTheBytesOfTheNetworkMounts) {
  LoadStatistics load;
  load.io.read_bytes = base::quantity::Bytes(4096);
  load.io.network_read_bytes = base::quantity::Bytes(1'288'490'188);
  load.io.network_written_bytes = base::quantity::Bytes(512);
  const std::string text = Text(LoadOf(load));
  EXPECT_NE(text.find(R"("read_bytes":4096,)"), std::string::npos) << text;
  EXPECT_NE(text.find(R"("network_read_bytes":1288490188,)"
                      R"("network_written_bytes":512)"),
            std::string::npos)
      << text;
}

// A write gives the same bytes, and a 0 where it measured none. The case writes
// 31.6 MiB to a server, and reads nothing from it.
TEST(ReportJsonTest, AWriteGivesTheBytesOfTheNetworkMounts) {
  WriteStatistics write;
  write.io.network_read_bytes = base::quantity::Bytes(0);
  write.io.network_written_bytes = base::quantity::Bytes(33'185'792);
  const std::string text = Text(WriteOf(write));
  EXPECT_NE(text.find(R"("network_read_bytes":0,)"
                      R"("network_written_bytes":33185792)"),
            std::string::npos)
      << text;
}

// Without a network mount there is nothing to measure, so the bytes are null,
// and not 0. The case is a load and a write with no figures.
TEST(ReportJsonTest, NetworkBytesAreNullWithoutANetworkMount) {
  const std::string load = Text(LoadOf(LoadStatistics{}));
  const std::string write = Text(WriteOf(WriteStatistics{}));
  for (const std::string& text : {load, write}) {
    EXPECT_NE(text.find(R"("network_read_bytes":null,)"
                        R"("network_written_bytes":null)"),
              std::string::npos)
        << text;
  }
}

// A checkpoint gives its time and its bytes, then its IO under the names that a
// write uses. The case compares the whole object.
TEST(ReportJsonTest, ACheckpointGivesItsIoAsAWriteDoes) {
  CheckpointWriteStatistics checkpoint;
  checkpoint.time = PhaseTime(4.0);
  checkpoint.bytes = base::quantity::Bytes(65'536);
  checkpoint.io.blocked = PhaseTime(3.0);
  checkpoint.io.written_bytes = base::quantity::Bytes(65'536);
  EXPECT_EQ(Text(CheckpointOf(checkpoint)),
            R"({"seconds":4.0,"bytes":65536,"blocked_seconds":3.0,)"
            R"("major_faults":0,"read_bytes":0,"written_bytes":65536,)"
            R"("network_read_bytes":null,"network_written_bytes":null,)"
            R"("sampled_disk_blocked_seconds":null,)"
            R"("sampled_network_blocked_seconds":null})");
}

// A load, a write and a checkpoint with a sampler's source and no wait
// caught give 0 for both sampled times, not null.
TEST(ReportJsonTest, SampledTimesAreZeroWhenNoSampleCaughtAWait) {
  LoadStatistics load;
  load.io.sampled_disk_blocked = PhaseTime(0.0);
  load.io.sampled_network_blocked = PhaseTime(0.0);
  WriteStatistics write;
  write.io = load.io;
  CheckpointWriteStatistics checkpoint;
  checkpoint.io = load.io;
  for (const std::string& text : {Text(LoadOf(load)), Text(WriteOf(write)),
                                  Text(CheckpointOf(checkpoint))}) {
    EXPECT_NE(text.find(R"("sampled_disk_blocked_seconds":0.0,)"
                        R"("sampled_network_blocked_seconds":0.0)"),
              std::string::npos)
        << text;
  }
}

// Without a source, as on a kernel that hides the threads' system calls,
// both sampled times are null.
TEST(ReportJsonTest, SampledTimesAreNullWithoutASource) {
  for (const std::string& text :
       {Text(LoadOf(LoadStatistics{})), Text(WriteOf(WriteStatistics{})),
        Text(CheckpointOf(CheckpointWriteStatistics{}))}) {
    EXPECT_NE(text.find(R"("sampled_disk_blocked_seconds":null,)"
                        R"("sampled_network_blocked_seconds":null)"),
              std::string::npos)
        << text;
  }
}

// The sampled times are seconds, each of its own resource.
TEST(ReportJsonTest, AWriteGivesTheTimeSampledOnEachResource) {
  WriteStatistics write;
  write.io.blocked = PhaseTime(0.25);
  write.io.sampled_disk_blocked = PhaseTime(1.5);
  write.io.sampled_network_blocked = PhaseTime(0.5);
  const std::string text = Text(WriteOf(write));
  EXPECT_NE(text.find(R"("blocked_seconds":0.25,)"), std::string::npos) << text;
  EXPECT_NE(text.find(R"("sampled_disk_blocked_seconds":1.5,)"
                      R"("sampled_network_blocked_seconds":0.5)"),
            std::string::npos)
      << text;
}

// A hint about a device gives the render node and then the device, since each
// machine may have a gpu0. The case compares the whole object. Its figure of
// 12 s, a whole number, is written as an integer.
TEST(ReportJsonTest, AHintAboutADeviceNamesItAfterItsRenderNode) {
  const Hint hint{
      .rule = "device-throttled",
      .render_node = base::identity::HostName("render-02"),
      .device = "gpu0",
      .figures = {{.name = "throttled_seconds", .value = 12.0}},
      .finding = "slowed down.",
      .remedy = "Cool it.",
  };
  EXPECT_EQ(Text(HintOf(hint)),
            R"({"rule":"device-throttled","render_node":"render-02",)"
            R"("device":"gpu0","figures":{"throttled_seconds":12},)"
            R"("finding":"slowed down.","remedy":"Cool it."})");
}

}  // namespace
}  // namespace umbra::contract::metric
