// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Checks the JSON objects of the frame statistics
// (include/umbra/render/report_json.h). The tests check that a load and a
// write give the bytes of the machine's network mounts, and null when the
// machine has no network mount.

#include "umbra/render/report_json.h"

#include <gtest/gtest.h>

#include <expected>
#include <string>

#include "umbra/core/error.h"
#include "umbra/ext/json/json.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::render {
namespace {

// `value` as compact JSON. The test fails when it cannot be written.
std::string Text(const ext::json::Value& value) {
  const std::expected<std::string, core::Error> text =
      ext::json::Serialize(value);
  EXPECT_TRUE(text.has_value()) << text.error().message();
  return text.value_or(std::string());
}

TEST(ReportJsonTest, ALoadGivesTheBytesOfTheNetworkMounts) {
  LoadStatistics load;
  load.io.read_bytes = 4096;
  load.io.network_read_bytes = 1'288'490'188;
  load.io.network_written_bytes = 512;
  const std::string text = Text(LoadOf(load));
  EXPECT_NE(text.find(R"("read_bytes":4096,)"), std::string::npos) << text;
  EXPECT_NE(text.find(R"("network_read_bytes":1288490188,)"
                      R"("network_written_bytes":512)"),
            std::string::npos)
      << text;
}

TEST(ReportJsonTest, AWriteGivesTheBytesOfTheNetworkMounts) {
  WriteStatistics write;
  write.io.network_read_bytes = 0;
  write.io.network_written_bytes = 33'185'792;
  const std::string text = Text(WriteOf(write));
  EXPECT_NE(text.find(R"("network_read_bytes":0,)"
                      R"("network_written_bytes":33185792)"),
            std::string::npos)
      << text;
}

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

}  // namespace
}  // namespace umbra::render
