// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests what a coordinator node and its render nodes share
// (include/umbra/network/discovery/cluster.h): the cluster's name, and the
// TXT record that a coordinator node announces.
//
// The record's keys are the two that ADR 0070 names, `version` and
// `commit`. Together they say the build that the handshake compares
// (include/umbra/base/core/build.h). The build is this binary's version and
// the commit it was built from.
//
// A cluster's name becomes the first label of a DNS name, so not every text
// will do. The tests make a name from text that fits, and none from other text.
//
// The tests spell the keys out, rather than take cluster.h's constants. So
// a change to the keys fails here, as a change to the ADR would. The
// bridge must be able to write the record, so a test encodes it as an
// announcement does.

#include "umbra/network/discovery/cluster.h"

#include <gtest/gtest.h>

#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"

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

// A coordinator node's TXT record holds its build's version and commit. The
// record holds two entries: one `version` and one `commit`. The commit is
// in full, with its mark of a tree with changes.
TEST(ClusterTest, TxtOfABuildSaysItsVersionAndItsWholeCommit) {
  const base::core::Build build{
      .version = "0.5.0",
      .commit = "0123456789abcdef0123456789abcdef01234567-dirty",
  };

  const std::vector<TxtEntry> txt = TxtOf(build);

  EXPECT_EQ(txt.size(), 2U);
  EXPECT_EQ(ValuesOf(txt, "version"), std::vector<std::string>{"0.5.0"});
  EXPECT_EQ(ValuesOf(txt, "commit"),
            std::vector<std::string>{
                "0123456789abcdef0123456789abcdef01234567-dirty"});
}

// The bridge can announce the TXT record of this build. An instance of the
// cluster `render` with that record encodes as an announcement.
TEST(ClusterTest, TxtOfThisBuildIsARecordTheBridgeAnnounces) {
  const Instance instance{
      .service_type = std::string(kServiceType),
      .name = "render",
      .host = base::identity::HostName("render-01"),
      .port = base::identity::Port{41234},
      .addresses = {{.octets = {192, 168, 1, 7}}},
      .txt = TxtOf(base::core::ThisBuild()),
  };

  EXPECT_TRUE(base::bridge::mdns::EncodeAnnouncement(instance).has_value());
}

// A cluster's name is text of 1 to 63 bytes, without a control character
// (RFC 6763, section 4.1.1) and without a dot. Such text makes a name that
// gives it back.
TEST(ClusterNameTest, IsMadeFromAnInstanceLabel) {
  const auto name = ClusterName::FromText("render farm 2");

  ASSERT_TRUE(name.has_value()) << name.error().message();
  EXPECT_EQ(name->Text(), "render farm 2");
  EXPECT_EQ(std::format("{}", *name), "render farm 2");
  EXPECT_TRUE(ClusterName::FromText(std::string(63, 'a')).has_value());
}

// Other text makes no name. The cases are the empty text, 64 bytes, a dot and a
// control character.
TEST(ClusterNameTest, IsNotMadeFromOtherText) {
  for (const std::string& text :
       {std::string(), std::string(64, 'a'), std::string("render.farm"),
        std::string("render\tfarm")}) {
    const auto name = ClusterName::FromText(text);

    ASSERT_FALSE(name.has_value()) << text;
    EXPECT_EQ(name.error().code(), base::core::ErrorCode::kInvalidArgument);
  }
}

// Only FromText makes a cluster's name: no text converts to one, and a
// name has no default.
TEST(ClusterNameTest, IsMadeOnlyByFromText) {
  static_assert(!std::is_convertible_v<std::string_view, ClusterName>);
  static_assert(!std::is_constructible_v<ClusterName, std::string_view>);
  static_assert(!std::is_constructible_v<ClusterName, std::string>);
  static_assert(!std::is_default_constructible_v<ClusterName>);
}

}  // namespace
}  // namespace umbra::network::discovery
