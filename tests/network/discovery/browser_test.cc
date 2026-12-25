// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a render node looks for the coordinator node of its cluster, how
// long it believes what it hears, and when it tries to connect. The code under
// test is the browser, a state machine
// (include/umbra/network/discovery/browser.h explains the search).
//
// The browser takes the time and the messages that the render node hears as
// arguments. So each test plays the part of the link, the local network with
// its other machines:
//
// 1. The test builds a coordinator node's announcement or goodbye with the
//    bridge's encoders (include/umbra/base/bridge/mdns/records.h).
// 2. The test decodes the message as the render node's socket would.
// 3. The test steps the time.
//
// No test opens a socket, and no test sleeps.
//
// The times that the tests check come from RFC 6762, not from the code:
//
// - The first query goes 20 to 120 ms after the start (section 5.2).
// - The next queries go one second apart, then at least twice as far apart
//   each time, up to an hour (section 5.2).
// - A record is refreshed at 80%, 85%, 90% and 95% of its TTL. Each
//   refresh is at most 2% of the TTL late (section 5.2).
// - A render node forgets a record at the end of its TTL (section 5.2), or on
//   a goodbye (section 10.1). The section has a cache wait one second after a
//   goodbye. The browser forgets at once.
// - The SRV record of an announcement lives 120 s (section 10).
//
// The waits between tries of a coordinator node come from
// docs/adr/0024-workers-find-their-coordinator-by-mdns.md: 1, 2, 4 and up to
// 30 seconds.

#include "umbra/network/discovery/browser.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/network/discovery/cluster.h"

namespace umbra::network::discovery {
namespace {

using std::chrono::hours;
using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::base::bridge::mdns::Instance;
using ::umbra::base::bridge::mdns::Message;
using ::umbra::base::identity::HostName;
using ::umbra::base::identity::Ipv4Address;
using ::umbra::base::identity::Port;

// The TTL of an announced SRV record (RFC 6762, section 10).
constexpr seconds kSrvTtl{120};

// The start of every test, an arbitrary time far from the clock's epoch.
const Clock::time_point kStart = Clock::time_point{} + hours(1);

// The coordinator node's address.
constexpr Ipv4Address kCoordinatorNodeAddress{.octets = {192, 168, 1, 7}};

// A second address of the coordinator node, on another interface.
constexpr Ipv4Address kSecondAddress{.octets = {10, 0, 0, 7}};

// The address of another machine.
constexpr Ipv4Address kOtherAddress{.octets = {192, 168, 1, 8}};

// Returns the cluster named `text`, which is a valid name. When it is not,
// the test aborts.
ClusterName Cluster(std::string_view text) {
  return ClusterName::FromText(text).value();
}

// Returns the instance of `cluster` that `host` serves on `port`. Its TXT
// record gives umbra's version, as a coordinator node announces it.
Instance MakeInstance(std::string cluster, std::string host,
                      std::uint16_t port) {
  return {
      .service_type = std::string(kServiceType),
      .name = std::move(cluster),
      .host = HostName(std::move(host)),
      .port = Port{port},
      .addresses = {kCoordinatorNodeAddress},
      .txt = {{.key = "version", .value = "0.1.0"}},
  };
}

// Returns the coordinator node of the cluster `render`.
Instance RenderCoordinatorNode() {
  return MakeInstance("render", "render-01", 41234);
}

// Returns `bytes` as the socket that hears them decodes them. When the
// encoding or the decoding fails, the test fails, and the result is an
// empty message.
Message Heard(
    const std::expected<std::vector<std::byte>, base::core::Error>& bytes) {
  EXPECT_TRUE(bytes.has_value());
  if (!bytes.has_value()) {
    return {};
  }
  std::expected<Message, base::core::Error> message =
      base::bridge::mdns::Decode(*bytes);
  EXPECT_TRUE(message.has_value());
  return std::move(message).value_or(Message{});
}

// Returns the announcement of `instance`, as the render node hears it.
Message Announcement(const Instance& instance) {
  return Heard(base::bridge::mdns::EncodeAnnouncement(instance));
}

// Returns the goodbye of `instance`, as the render node hears it.
Message Goodbye(const Instance& instance) {
  return Heard(base::bridge::mdns::EncodeGoodbye(instance));
}

// Returns the coordinator node that RenderCoordinatorNode announces, as the
// render node finds it at kCoordinatorNodeAddress.
CoordinatorNode ExpectedCoordinatorNode() {
  return {
      .host = HostName("render-01"),
      .endpoint = {.address = kCoordinatorNodeAddress, .port = Port{41234}},
  };
}

// Returns a browser of the cluster `render` that finds its coordinator node at
// `now`. The coordinator node is ready at once.
Browser FoundAt(Clock::time_point now) {
  Browser browser(Cluster("render"), 7, kStart);
  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(RenderCoordinatorNode()), kCoordinatorNodeAddress, now);
  EXPECT_EQ(events.size(), 1U);
  return browser;
}

// Returns the coordinator node that `browser` offers at `now`. When the browser
// offers none, the result is a coordinator node with no host.
CoordinatorNode ReadyAt(const Browser& browser, Clock::time_point now) {
  return browser.Ready(now).value_or(CoordinatorNode{});
}

// The browser's queries back off from one second apart to an hour apart
// (section 5.2). The first query goes after a random 20 to 120 ms, so that
// render nodes started together do not ask in step. The first two queries
// go a second apart. Each interval is then at least twice the one before,
// up to an hour. Slow queries lose nothing, because a coordinator node that
// starts later announces itself unasked.
TEST(BrowserTest, QueriesBackOffFromOneSecondToAnHour) {
  Browser browser(Cluster("render"), 7, kStart);
  Clock::time_point now = browser.Deadline();
  EXPECT_GE(now, kStart + milliseconds(20));
  EXPECT_LE(now, kStart + milliseconds(120));
  EXPECT_FALSE(browser.IsQueryDue(now - milliseconds(1)));

  std::vector<Clock::duration> intervals;
  for (int i = 0; i < 16; ++i) {
    ASSERT_TRUE(browser.IsQueryDue(now));
    browser.Queried(now);
    const Clock::time_point next = browser.Deadline();
    EXPECT_FALSE(browser.IsQueryDue(next - milliseconds(1)));
    intervals.push_back(next - now);
    now = next;
  }

  EXPECT_EQ(intervals.front(), seconds(1));
  for (std::size_t i = 1; i < intervals.size(); ++i) {
    EXPECT_GE(intervals.at(i),
              std::min<Clock::duration>(2 * intervals.at(i - 1), hours(1)));
    EXPECT_LE(intervals.at(i), hours(1));
  }
  EXPECT_EQ(intervals.back(), hours(1));
}

// Each browser draws its own wait before the first query, from 20 to
// 120 ms. Browsers of 16 seeds do not all draw the same wait.
TEST(BrowserTest, FirstQueryWaitIsRandom) {
  std::vector<Clock::time_point> firsts;
  for (std::uint64_t seed = 0; seed < 16; ++seed) {
    const Browser browser(Cluster("render"), seed, kStart);
    firsts.push_back(browser.Deadline());
    EXPECT_GE(firsts.back(), kStart + milliseconds(20));
    EXPECT_LE(firsts.back(), kStart + milliseconds(120));
  }
  EXPECT_NE(std::ranges::min(firsts), std::ranges::max(firsts));
}

// The announcement of `render._umbra._tcp.local.` gives the coordinator node
// of the cluster `render`. Its SRV record gives the host and the port. The
// source of the message is the address to connect to. The coordinator node is
// ready at once.
TEST(BrowserTest, FindsTheCoordinatorNodeOfItsCluster) {
  Browser browser(Cluster("render"), 7, kStart);
  const Clock::time_point heard = kStart + seconds(1);

  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(RenderCoordinatorNode()), kCoordinatorNodeAddress, heard);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
  EXPECT_EQ(events.at(0).coordinator_node, ExpectedCoordinatorNode());
  EXPECT_EQ(events.at(0).coordinator_node.endpoint.address,
            kCoordinatorNodeAddress);
  EXPECT_EQ(ReadyAt(browser, heard), ExpectedCoordinatorNode());
  EXPECT_EQ(ReadyAt(browser, heard).endpoint.address, kCoordinatorNodeAddress);
  EXPECT_EQ(Describe(events.at(0).coordinator_node),
            "render-01 (192.168.1.7:41234)");
}

// Cluster names compare without regard to ASCII case, as instance labels
// do (RFC 1034, section 3.1). A browser of the cluster `Render` finds the
// coordinator node of `render`.
TEST(BrowserTest, ClusterNamesIgnoreCase) {
  Browser browser(Cluster("Render"), 7, kStart);

  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(RenderCoordinatorNode()), kCoordinatorNodeAddress, kStart);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
}

// The browser ignores the coordinator nodes of other clusters. Several clusters
// can share a network, and the render node hears every announcement of
// `_umbra._tcp`. An announcement of the cluster `lighting` finds nothing.
TEST(BrowserTest, IgnoresAnotherClustersCoordinatorNode) {
  Browser browser(Cluster("render"), 7, kStart);

  EXPECT_TRUE(
      browser
          .Receive(Announcement(MakeInstance("lighting", "render-02", 5000)),
                   kOtherAddress, kStart)
          .empty());

  EXPECT_FALSE(browser.Ready(kStart).has_value());
}

// The browser learns only from responses, and queries change nothing. A
// coordinator node's probe finds nothing.
TEST(BrowserTest, IgnoresQueries) {
  Browser browser(Cluster("render"), 7, kStart);

  EXPECT_TRUE(browser
                  .Receive(Heard(base::bridge::mdns::EncodeProbe(
                               RenderCoordinatorNode())),
                           kCoordinatorNodeAddress, kStart)
                  .empty());

  EXPECT_FALSE(browser.Ready(kStart).has_value());
}

// The browser offers a coordinator node whatever its TXT record holds. The
// handshake decides whether a render node and a coordinator node pair, by their
// builds (docs/adr/0057-the-protocol-has-no-version-of-its-own.md). The
// records do not decide it. Here the TXT record holds keys that the render
// node does not read: `proto` and another umbra version. The browser finds
// the coordinator node once and offers it at once.
TEST(BrowserTest, OffersACoordinatorNodeWhateverItsTxtRecordHolds) {
  Browser browser(Cluster("render"), 7, kStart);
  Instance instance = RenderCoordinatorNode();
  instance.txt = {
      {.key = "proto", .value = "3"},
      {.key = "umbra", .value = "0.2.1"},
  };
  const Message announcement = Announcement(instance);

  const std::vector<BrowseEvent> first =
      browser.Receive(announcement, kCoordinatorNodeAddress, kStart);
  const std::vector<BrowseEvent> again = browser.Receive(
      announcement, kCoordinatorNodeAddress, kStart + seconds(1));

  ASSERT_EQ(first.size(), 1U);
  EXPECT_EQ(first.at(0).kind, BrowseEventKind::kFound);
  EXPECT_EQ(first.at(0).coordinator_node, ExpectedCoordinatorNode());
  EXPECT_TRUE(again.empty());
  EXPECT_EQ(browser.Ready(kStart + seconds(1)), ExpectedCoordinatorNode());
}

// The browser forgets a coordinator node at once when the coordinator node says
// goodbye. A coordinator node that ends its run withdraws its records at a TTL
// of 0 (section 10.1). The browser then has no coordinator node to offer.
TEST(BrowserTest, ForgetsACoordinatorNodeThatSaysGoodbye) {
  Browser browser = FoundAt(kStart);

  const std::vector<BrowseEvent> events =
      browser.Receive(Goodbye(RenderCoordinatorNode()), kCoordinatorNodeAddress,
                      kStart + seconds(5));

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kWithdrawn);
  EXPECT_EQ(events.at(0).coordinator_node, ExpectedCoordinatorNode());
  EXPECT_FALSE(browser.Ready(kStart + seconds(5)).has_value());
}

// A goodbye withdraws only the records of the machine that sends it. A
// goodbye of the cluster `render` from another host and port, such as an
// old coordinator node's, leaves the browser's coordinator node in place.
TEST(BrowserTest, KeepsItsCoordinatorNodeOnAnotherMachinesGoodbye) {
  Browser browser = FoundAt(kStart);

  EXPECT_TRUE(browser
                  .Receive(Goodbye(MakeInstance("render", "render-02", 5000)),
                           kOtherAddress, kStart + seconds(5))
                  .empty());

  EXPECT_EQ(ReadyAt(browser, kStart + seconds(5)), ExpectedCoordinatorNode());
}

// The browser forgets a coordinator node when the coordinator node's records
// expire. With no goodbye, as when a coordinator node fails, the browser keeps
// the coordinator node for the TTL of its SRV record, 120 s.
TEST(BrowserTest, ForgetsACoordinatorNodeWhoseRecordsExpire) {
  Browser browser = FoundAt(kStart);

  EXPECT_TRUE(browser.Poll(kStart + kSrvTtl - milliseconds(1)).empty());
  EXPECT_LE(browser.Deadline(), kStart + kSrvTtl);
  const std::vector<BrowseEvent> events = browser.Poll(kStart + kSrvTtl);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kExpired);
  EXPECT_EQ(events.at(0).coordinator_node, ExpectedCoordinatorNode());
  EXPECT_FALSE(browser.Ready(kStart + kSrvTtl).has_value());
}

// A new announcement of the same coordinator node renews its records. The
// coordinator node lives one TTL from the last announcement heard.
TEST(BrowserTest, AnAnnouncementRenewsTheCoordinatorNode) {
  Browser browser = FoundAt(kStart);
  const Clock::time_point renewed = kStart + seconds(100);

  EXPECT_TRUE(browser
                  .Receive(Announcement(RenderCoordinatorNode()),
                           kCoordinatorNodeAddress, renewed)
                  .empty());

  EXPECT_TRUE(browser.Poll(kStart + kSrvTtl).empty());
  EXPECT_TRUE(browser.Poll(renewed + kSrvTtl - milliseconds(1)).empty());
  EXPECT_EQ(browser.Poll(renewed + kSrvTtl).size(), 1U);
}

// Sends the browser's queries from kStart until they are an hour apart. Returns
// a time just after the last query, when the next query is more than half an
// hour away.
Clock::time_point QueryUntilHourly(Browser& browser) {
  Clock::time_point now = browser.Deadline();
  while (now < kStart + hours(3)) {
    browser.Queried(now);
    now = browser.Deadline();
  }
  return now - hours(1) + milliseconds(1);
}

// The browser refreshes its coordinator node at 80%, 85%, 90% and 95% of the
// records' TTL (section 5.2). So a coordinator node that is still there answers
// before its records expire. Each refresh is at most 2% of the TTL late.
// The browser also sends queries that look for new coordinator nodes. The test
// first sends those until they are an hour apart. So every query due within the
// TTL is a refresh.
TEST(BrowserTest, RefreshesTheCoordinatorNodeAt80To95PercentOfItsTtl) {
  Browser browser(Cluster("render"), 7, kStart);
  const Clock::time_point heard = QueryUntilHourly(browser);
  ASSERT_EQ(browser
                .Receive(Announcement(RenderCoordinatorNode()),
                         kCoordinatorNodeAddress, heard)
                .size(),
            1U);

  for (const int percent : {80, 85, 90, 95}) {
    const Clock::time_point earliest = heard + (kSrvTtl * percent / 100);
    const Clock::time_point latest = heard + (kSrvTtl * (percent + 2) / 100);
    EXPECT_FALSE(browser.IsQueryDue(earliest - milliseconds(1))) << percent;
    ASSERT_TRUE(browser.IsQueryDue(latest)) << percent;
    browser.Queried(latest);
  }
  EXPECT_FALSE(browser.IsQueryDue(heard + kSrvTtl - milliseconds(1)));
}

// After a failure to connect, the browser offers the coordinator node again
// after 1, 2, 4 and up to 30 seconds (ADR 0024). A failure comes, for
// example, from a failed coordinator node whose announcement a cache still
// holds. The waits are short enough to join a coordinator node that is only
// slow. They are long enough not to flood one that is gone.
TEST(BrowserTest, TriesToConnectAgainAfter1To30Seconds) {
  Browser browser = FoundAt(kStart);
  Clock::time_point now = kStart;
  for (const int wait : {1, 2, 4, 8, 16, 30, 30}) {
    ASSERT_EQ(ReadyAt(browser, now), ExpectedCoordinatorNode()) << wait;
    browser.Failed(now);
    EXPECT_FALSE(
        browser.Ready(now + seconds(wait) - milliseconds(1)).has_value())
        << wait;
    EXPECT_LE(browser.Deadline(), now + seconds(wait)) << wait;
    now += seconds(wait);
    // The test keeps the coordinator node's records alive, as the coordinator
    // node's answers to the refreshes would.
    static_cast<void>(browser.Receive(Announcement(RenderCoordinatorNode()),
                                      kCoordinatorNodeAddress, now));
  }
  EXPECT_EQ(ReadyAt(browser, now), ExpectedCoordinatorNode());
}

// The browser does not offer again a coordinator node that refused the render
// node, while the coordinator node is known. Such a coordinator node, of
// another build of umbra for example, refuses the render node on every try. So
// the render node warns once per coordinator node. The browser offers two
// coordinator nodes at once:
//
// - the same coordinator node, once it says goodbye and announces itself again,
//   as a coordinator node restarted on another build does;
// - a new coordinator node of the cluster.
TEST(BrowserTest, ACoordinatorNodeThatRefusedIsNotOfferedAgain) {
  Browser browser = FoundAt(kStart);
  ASSERT_EQ(ReadyAt(browser, kStart), ExpectedCoordinatorNode());
  browser.Refused();

  EXPECT_FALSE(browser.Ready(kStart + seconds(30)).has_value());
  static_cast<void>(browser.Receive(Announcement(RenderCoordinatorNode()),
                                    kCoordinatorNodeAddress,
                                    kStart + seconds(60)));
  EXPECT_FALSE(browser.Ready(kStart + seconds(60)).has_value());

  const Clock::time_point restarted = kStart + seconds(90);
  ASSERT_EQ(browser
                .Receive(Goodbye(RenderCoordinatorNode()),
                         kCoordinatorNodeAddress, restarted)
                .size(),
            1U);
  static_cast<void>(browser.Receive(Announcement(RenderCoordinatorNode()),
                                    kCoordinatorNodeAddress, restarted));
  EXPECT_EQ(ReadyAt(browser, restarted), ExpectedCoordinatorNode());

  browser.Refused();
  const Clock::time_point replaced = kStart + seconds(120);
  static_cast<void>(
      browser.Receive(Announcement(MakeInstance("render", "render-02", 5000)),
                      kOtherAddress, replaced));
  EXPECT_EQ(ReadyAt(browser, replaced).host, HostName("render-02"));
}

// The browser offers a new coordinator node of the cluster at once. The new
// coordinator node is on another host or port, and replaces the old one. The
// old coordinator node failed 4 times. The wait after the new coordinator
// node's first failure is back at 1 s, because the new coordinator node had not
// failed.
TEST(BrowserTest, ANewCoordinatorNodeIsTriedAtOnce) {
  Browser browser = FoundAt(kStart);
  Clock::time_point now = kStart;
  for (int i = 0; i < 4; ++i) {
    browser.Failed(now);
  }
  now += seconds(1);

  const std::vector<BrowseEvent> events =
      browser.Receive(Announcement(MakeInstance("render", "render-02", 5000)),
                      kOtherAddress, now);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
  const CoordinatorNode fresh{
      .host = HostName("render-02"),
      .endpoint = {.address = kOtherAddress, .port = Port{5000}},
  };
  EXPECT_EQ(events.at(0).coordinator_node, fresh);
  EXPECT_EQ(ReadyAt(browser, now), fresh);
  EXPECT_EQ(ReadyAt(browser, now).endpoint.address, kOtherAddress);
  browser.Failed(now);
  EXPECT_FALSE(browser.Ready(now + milliseconds(999)).has_value());
  EXPECT_EQ(ReadyAt(browser, now + seconds(1)), fresh);
}

// Has the render node join the coordinator node of `browser` at `now`, and
// leave its run at once, unable to go on.
void JoinAndFail(Browser& browser, Clock::time_point now) {
  ASSERT_EQ(ReadyAt(browser, now), ExpectedCoordinatorNode());
  browser.Joined(ExpectedCoordinatorNode());
  browser.Failed(now);
}

// Returns a browser that offers its coordinator node at `now`, after 4 joins
// whose runs failed. The next failure waits 16 s.
Browser FailedFourRunsBy(Clock::time_point now) {
  Clock::time_point joined = now - seconds(1 + 2 + 4 + 8);
  Browser browser = FoundAt(joined);
  for (const int wait : {1, 2, 4, 8}) {
    JoinAndFail(browser, joined);
    joined += seconds(wait);
  }
  return browser;
}

// A run that the render node cannot go on with counts as a failed try, though
// the connection succeeded. A render node whose stage does not open joins, and
// fails, each time. The browser offers the coordinator node again after 1, 2,
// 4 and up to 30 seconds, and goes on offering it, since the stage may come
// back.
TEST(BrowserTest, WaitsLongerAfterEachRunThatFails) {
  Browser browser = FoundAt(kStart);
  Clock::time_point now = kStart;
  for (const int wait : {1, 2, 4, 8, 16, 30, 30}) {
    JoinAndFail(browser, now);
    EXPECT_FALSE(
        browser.Ready(now + seconds(wait) - milliseconds(1)).has_value())
        << wait;
    EXPECT_LE(browser.Deadline(), now + seconds(wait)) << wait;
    now += seconds(wait);
    // The test keeps the coordinator node's records alive, as the coordinator
    // node's answers to the refreshes would.
    static_cast<void>(browser.Receive(Announcement(RenderCoordinatorNode()),
                                      kCoordinatorNodeAddress, now));
  }
  EXPECT_EQ(ReadyAt(browser, now), ExpectedCoordinatorNode());
}

// Failed connections and failed runs share one wait. A connection that succeeds
// does not take it back to 1 s, since the run that follows may fail again.
TEST(BrowserTest, AConnectionThatSucceedsDoesNotResetTheWait) {
  Browser browser = FoundAt(kStart);
  browser.Failed(kStart);
  const Clock::time_point joined = kStart + seconds(1);

  JoinAndFail(browser, joined);

  EXPECT_FALSE(browser.Ready(joined + milliseconds(1999)).has_value());
  EXPECT_EQ(ReadyAt(browser, joined + seconds(2)), ExpectedCoordinatorNode());
}

// The waits start again from 1 s once the render node leaves a run that it
// could go on with, because the run ended or the render node was asked to
// leave. The wait after that run is the first one, 1 s. A failure after it
// waits 2 s.
TEST(BrowserTest, LeavingARunStartsTheWaitsAgain) {
  Browser browser = FailedFourRunsBy(kStart);
  browser.Joined(ExpectedCoordinatorNode());
  browser.Left(kStart);

  EXPECT_FALSE(browser.Ready(kStart + milliseconds(999)).has_value());
  const Clock::time_point again = kStart + seconds(1);
  JoinAndFail(browser, again);
  EXPECT_FALSE(browser.Ready(again + milliseconds(1999)).has_value());
  EXPECT_EQ(ReadyAt(browser, again + seconds(2)), ExpectedCoordinatorNode());
}

// The waits start again from 1 s for another coordinator node of the cluster.
// The browser offers it at once, though it waits to offer the old one, whose
// runs failed. The first run of the new one that fails is followed by a wait of
// 1 s.
TEST(BrowserTest, ANewCoordinatorNodeStartsTheWaitsOfFailedRunsAgain) {
  Browser browser = FailedFourRunsBy(kStart);
  JoinAndFail(browser, kStart);
  const Clock::time_point found = kStart + seconds(1);
  static_cast<void>(
      browser.Receive(Announcement(MakeInstance("render", "render-02", 5000)),
                      kOtherAddress, found));
  const CoordinatorNode fresh = ReadyAt(browser, found);
  ASSERT_EQ(fresh.host, HostName("render-02"));

  browser.Joined(fresh);
  browser.Failed(found);

  EXPECT_FALSE(browser.Ready(found + milliseconds(999)).has_value());
  EXPECT_EQ(ReadyAt(browser, found + seconds(1)), fresh);
}

// A coordinator node heard from a second address is the same coordinator node.
// A coordinator node on two interfaces of the link is heard from two addresses.
// The host and the port name the coordinator node. The browser does not find it
// again, and still reaches it at the address heard first.
TEST(BrowserTest, ACoordinatorNodeHeardOnASecondAddressIsTheSame) {
  Browser browser = FoundAt(kStart);

  EXPECT_TRUE(browser
                  .Receive(Announcement(RenderCoordinatorNode()),
                           kSecondAddress, kStart + seconds(1))
                  .empty());

  EXPECT_EQ(ReadyAt(browser, kStart + seconds(1)).endpoint.address,
            kCoordinatorNodeAddress);
}

// The browser offers a joined coordinator node again only once its run is over
// for the render node. While the render node renders for its coordinator node,
// the browser offers nothing. Once the render node leaves, the browser offers
// the coordinator node again a second later. That second is time enough to hear
// the goodbye of a coordinator node that ended its run.
TEST(BrowserTest, AJoinedCoordinatorNodeIsOfferedAgainOnlyAfterLeaving) {
  Browser browser = FoundAt(kStart);
  browser.Joined(ExpectedCoordinatorNode());

  EXPECT_FALSE(browser.Ready(kStart + seconds(10)).has_value());

  const Clock::time_point left = kStart + seconds(20);
  browser.Left(left);
  EXPECT_FALSE(browser.Ready(left + milliseconds(999)).has_value());
  EXPECT_EQ(ReadyAt(browser, left + seconds(1)), ExpectedCoordinatorNode());
}

// The browser offers the cluster's next coordinator node after the joined one
// says goodbye. So a long-lived render node serves one run after another
// (ADR 0024). Here the joined coordinator node ends its run and says goodbye.
// The next coordinator node, on port 41300, is found and offered.
TEST(BrowserTest, ServesTheNextCoordinatorNodeAfterAGoodbye) {
  Browser browser = FoundAt(kStart);
  browser.Joined(ExpectedCoordinatorNode());
  ASSERT_EQ(browser
                .Receive(Goodbye(RenderCoordinatorNode()),
                         kCoordinatorNodeAddress, kStart + seconds(30))
                .size(),
            1U);

  const Clock::time_point next = kStart + seconds(40);
  const Instance successor = MakeInstance("render", "render-01", 41300);
  const std::vector<BrowseEvent> events =
      browser.Receive(Announcement(successor), kCoordinatorNodeAddress, next);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
  EXPECT_EQ(ReadyAt(browser, next).endpoint.port, Port{41300});
}

}  // namespace
}  // namespace umbra::network::discovery
