// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of what a coordinator and its render nodes share (see
// include/umbra/discovery/cluster.h): here, the TXT record a coordinator
// announces. Its keys are those ADR 0070 names, `version` and `commit`,
// and together they say the build the handshake compares
// (include/umbra/cluster/transport.h): this binary's version and the
// commit it was built from. The keys are spelled out, not taken from
// cluster.h's constants, so that a change to them fails here as the ADR's
// change it would be. The record must be one the bridge writes, so the
// test encodes it as an announcement would.

#include "umbra/discovery/cluster.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "umbra/core/build_info.h"
#include "umbra/core/version.h"
#include "umbra/ext/mdns/records.h"

namespace umbra::discovery {
namespace {

using ::umbra::ext::mdns::Instance;
using ::umbra::ext::mdns::TxtEntry;

// The values of `key` in `txt`, in their order: none when it has no such
// entry.
std::vector<std::string> ValuesOf(const std::vector<TxtEntry>& txt,
                                  const std::string& key) {
  std::vector<std::string> values;
  for (const TxtEntry& entry : txt) {
    if (entry.key == key) {
      values.push_back(entry.value);
    }
  }
  return values;
}

TEST(ClusterTest, TxtOfThisBuildSaysTheVersionAndTheCommitOfThisBuild) {
  const std::vector<TxtEntry> txt = TxtOfThisBuild();

  EXPECT_EQ(txt.size(), 2U);
  EXPECT_EQ(ValuesOf(txt, "version"),
            std::vector<std::string>{std::string(core::Version())});
  EXPECT_EQ(ValuesOf(txt, "commit"),
            std::vector<std::string>{std::string(core::GetBuildInfo().commit)});
}

TEST(ClusterTest, TxtOfThisBuildIsARecordTheBridgeAnnounces) {
  const Instance instance{
      .service_type = std::string(kServiceType),
      .name = "render",
      .host = "render-01",
      .port = 41234,
      .addresses = {{.octets = {192, 168, 1, 7}}},
      .txt = TxtOfThisBuild(),
  };

  EXPECT_TRUE(ext::mdns::EncodeAnnouncement(instance).has_value());
}

}  // namespace
}  // namespace umbra::discovery
