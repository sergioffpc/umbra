// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the TXT record that a coordinator node announces. The record is part of
// what a coordinator node and its render nodes share
// (include/umbra/network/discovery/cluster.h).
//
// The record's keys are the two that ADR 0070 names, `version` and
// `commit`. Together they say the build that the handshake compares
// (include/umbra/network/transport/transport.h). The build is this binary's
// version and the commit it was built from.
//
// The tests spell the keys out, rather than take cluster.h's constants. So
// a change to the keys fails here, as a change to the ADR would. The
// bridge must be able to write the record, so a test encodes it as an
// announcement does.

#include "umbra/network/discovery/cluster.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/build_info.h"
#include "umbra/base/core/version.h"

namespace umbra::network::discovery {
namespace {

using ::umbra::base::bridge::mdns::Instance;
using ::umbra::base::bridge::mdns::TxtEntry;

// Returns the values of `key` in `txt`, in their order. The result is
// empty when `txt` has no such entry.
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

// The TXT record of this build holds this build's version and commit. The
// record holds two entries: one `version` and one `commit`.
TEST(ClusterTest, TxtOfThisBuildSaysTheVersionAndTheCommitOfThisBuild) {
  const std::vector<TxtEntry> txt = TxtOfThisBuild();

  EXPECT_EQ(txt.size(), 2U);
  EXPECT_EQ(ValuesOf(txt, "version"),
            std::vector<std::string>{std::string(base::core::Version())});
  EXPECT_EQ(
      ValuesOf(txt, "commit"),
      std::vector<std::string>{std::string(base::core::GetBuildInfo().commit)});
}

// The bridge can announce the TXT record of this build. An instance of the
// cluster `render` with that record encodes as an announcement.
TEST(ClusterTest, TxtOfThisBuildIsARecordTheBridgeAnnounces) {
  const Instance instance{
      .service_type = std::string(kServiceType),
      .name = "render",
      .host = "render-01",
      .port = 41234,
      .addresses = {{.octets = {192, 168, 1, 7}}},
      .txt = TxtOfThisBuild(),
  };

  EXPECT_TRUE(base::bridge::mdns::EncodeAnnouncement(instance).has_value());
}

}  // namespace
}  // namespace umbra::network::discovery
