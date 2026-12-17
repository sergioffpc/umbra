// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the browser, the render node's half of discovery
// (include/umbra/discovery/browser.h). The browser is a state machine. It
// looks for the coordinator of the render node's cluster. It keeps the
// coordinator while the coordinator's records live, and says when to
// connect to it.
//
// The browser takes the time and the messages that the render node hears
// as arguments. So each test plays the link:
//
// 1. The test builds a coordinator's announcement or goodbye with the
//    bridge's encoders (include/umbra/ext/mdns/records.h).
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
// - A cache forgets a record at the end of its TTL, or at once on a
//   goodbye (section 10.1).
// - The SRV record of an announcement lives 120 s (section 10).
//
// The waits between tries to connect come from ADR 0024: 1, 2, 4 and up to
// 30 seconds.

#include "umbra/discovery/browser.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/records.h"

namespace umbra::discovery {
namespace {

using std::chrono::hours;
using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::ext::mdns::Instance;
using ::umbra::ext::mdns::Ipv4Address;
using ::umbra::ext::mdns::Message;

// The TTL of an announced SRV record (RFC 6762, section 10).
constexpr seconds kSrvTtl{120};

// The start of every test, an arbitrary time far from the clock's epoch.
const Clock::time_point kStart = Clock::time_point{} + hours(1);

// The coordinator's address.
constexpr Ipv4Address kCoordinatorAddress{.octets = {192, 168, 1, 7}};

// A second address of the coordinator, on another interface.
constexpr Ipv4Address kSecondAddress{.octets = {10, 0, 0, 7}};

// The address of another machine.
constexpr Ipv4Address kOtherAddress{.octets = {192, 168, 1, 8}};

// Returns the instance of `cluster` that `host` serves on `port`. Its TXT
// record gives umbra's version, as a coordinator announces it.
Instance MakeInstance(std::string cluster, std::string host,
                      std::uint16_t port) {
  return {
      .service_type = std::string(kServiceType),
      .name = std::move(cluster),
      .host = std::move(host),
      .port = port,
      .addresses = {kCoordinatorAddress},
      .txt = {{.key = "version", .value = "0.1.0"}},
  };
}

// Returns the coordinator of the cluster `render`.
Instance RenderCoordinator() {
  return MakeInstance("render", "render-01", 41234);
}

// Returns `bytes` as the socket that hears them decodes them. When the
// encoding or the decoding fails, the test fails, and the result is an
// empty message.
Message Heard(const std::expected<std::vector<std::byte>, core::Error>& bytes) {
  EXPECT_TRUE(bytes.has_value());
  if (!bytes.has_value()) {
    return {};
  }
  std::expected<Message, core::Error> message = ext::mdns::Decode(*bytes);
  EXPECT_TRUE(message.has_value());
  return std::move(message).value_or(Message{});
}

// Returns the announcement of `instance`, as the render node hears it.
Message Announcement(const Instance& instance) {
  return Heard(ext::mdns::EncodeAnnouncement(instance));
}

// Returns the goodbye of `instance`, as the render node hears it.
Message Goodbye(const Instance& instance) {
  return Heard(ext::mdns::EncodeGoodbye(instance));
}

// Returns the coordinator that RenderCoordinator announces, as the render
// node finds it at kCoordinatorAddress.
Coordinator ExpectedCoordinator() {
  return {
      .host = "render-01",
      .address = kCoordinatorAddress,
      .port = 41234,
  };
}

// Returns a browser of the cluster `render` that finds its coordinator at
// `now`. The coordinator is ready at once.
Browser FoundAt(Clock::time_point now) {
  Browser browser("render", 7, kStart);
  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(RenderCoordinator()), kCoordinatorAddress, now);
  EXPECT_EQ(events.size(), 1U);
  return browser;
}

// Returns the coordinator that `browser` offers at `now`. When the browser
// offers none, the result is a coordinator with no host.
Coordinator ReadyAt(const Browser& browser, Clock::time_point now) {
  return browser.Ready(now).value_or(Coordinator{});
}

// The browser's queries back off from one second apart to an hour apart
// (section 5.2). The first query goes after a random 20 to 120 ms, so that
// render nodes started together do not ask in step. The first two queries
// go a second apart. Each interval is then at least twice the one before,
// up to an hour. Slow queries lose nothing, because a coordinator that
// starts later announces itself unasked.
TEST(BrowserTest, QueriesBackOffFromOneSecondToAnHour) {
  Browser browser("render", 7, kStart);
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
    const Browser browser("render", seed, kStart);
    firsts.push_back(browser.Deadline());
    EXPECT_GE(firsts.back(), kStart + milliseconds(20));
    EXPECT_LE(firsts.back(), kStart + milliseconds(120));
  }
  EXPECT_NE(std::ranges::min(firsts), std::ranges::max(firsts));
}

// The announcement of `render._umbra._tcp.local.` gives the coordinator
// of the cluster `render`. Its SRV record gives the host and the port. The
// source of the message is the address to connect to. The coordinator is
// ready at once.
TEST(BrowserTest, FindsTheCoordinatorOfItsCluster) {
  Browser browser("render", 7, kStart);
  const Clock::time_point heard = kStart + seconds(1);

  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(RenderCoordinator()), kCoordinatorAddress, heard);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
  EXPECT_EQ(events.at(0).coordinator, ExpectedCoordinator());
  EXPECT_EQ(events.at(0).coordinator.address, kCoordinatorAddress);
  EXPECT_EQ(ReadyAt(browser, heard), ExpectedCoordinator());
  EXPECT_EQ(ReadyAt(browser, heard).address, kCoordinatorAddress);
  EXPECT_EQ(Describe(events.at(0).coordinator),
            "render-01 (192.168.1.7:41234)");
}

// Cluster names compare without regard to ASCII case, as instance labels
// do (RFC 1034, section 3.1). A browser of the cluster `Render` finds the
// coordinator of `render`.
TEST(BrowserTest, ClusterNamesIgnoreCase) {
  Browser browser("Render", 7, kStart);

  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(RenderCoordinator()), kCoordinatorAddress, kStart);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
}

// The browser ignores the coordinators of other clusters. Several clusters
// can share a network, and the render node hears every announcement of
// `_umbra._tcp`. An announcement of the cluster `lighting` finds nothing.
TEST(BrowserTest, IgnoresAnotherClustersCoordinator) {
  Browser browser("render", 7, kStart);

  EXPECT_TRUE(
      browser
          .Receive(Announcement(MakeInstance("lighting", "render-02", 5000)),
                   kOtherAddress, kStart)
          .empty());

  EXPECT_FALSE(browser.Ready(kStart).has_value());
}

// The browser learns only from responses, and queries change nothing. A
// coordinator's probe finds nothing.
TEST(BrowserTest, IgnoresQueries) {
  Browser browser("render", 7, kStart);

  EXPECT_TRUE(browser
                  .Receive(Heard(ext::mdns::EncodeProbe(RenderCoordinator())),
                           kCoordinatorAddress, kStart)
                  .empty());

  EXPECT_FALSE(browser.Ready(kStart).has_value());
}

// The browser offers a coordinator whatever its TXT record holds. The
// handshake decides whether a render node and a coordinator pair, by their
// builds (docs/adr/0057-the-protocol-has-no-version-of-its-own.md). The
// records do not decide it. Here the TXT record holds keys that the render
// node does not read: `proto` and another umbra version. The browser finds
// the coordinator once and offers it at once.
TEST(BrowserTest, OffersACoordinatorWhateverItsTxtRecordHolds) {
  Browser browser("render", 7, kStart);
  Instance instance = RenderCoordinator();
  instance.txt = {
      {.key = "proto", .value = "3"},
      {.key = "umbra", .value = "0.2.1"},
  };
  const Message announcement = Announcement(instance);

  const std::vector<BrowseEvent> first =
      browser.Receive(announcement, kCoordinatorAddress, kStart);
  const std::vector<BrowseEvent> again =
      browser.Receive(announcement, kCoordinatorAddress, kStart + seconds(1));

  ASSERT_EQ(first.size(), 1U);
  EXPECT_EQ(first.at(0).kind, BrowseEventKind::kFound);
  EXPECT_EQ(first.at(0).coordinator, ExpectedCoordinator());
  EXPECT_TRUE(again.empty());
  EXPECT_EQ(browser.Ready(kStart + seconds(1)), ExpectedCoordinator());
}

// The browser forgets a coordinator at once when the coordinator says
// goodbye. A coordinator that ends its run withdraws its records at a TTL of
// 0 (section 10.1). The browser then has no coordinator to offer.
TEST(BrowserTest, ForgetsACoordinatorThatSaysGoodbye) {
  Browser browser = FoundAt(kStart);

  const std::vector<BrowseEvent> events = browser.Receive(
      Goodbye(RenderCoordinator()), kCoordinatorAddress, kStart + seconds(5));

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kWithdrawn);
  EXPECT_EQ(events.at(0).coordinator, ExpectedCoordinator());
  EXPECT_FALSE(browser.Ready(kStart + seconds(5)).has_value());
}

// A goodbye withdraws only the records of the machine that sends it. A
// goodbye of the cluster `render` from another host and port, such as an
// old coordinator's, leaves the browser's coordinator in place.
TEST(BrowserTest, KeepsItsCoordinatorOnAnotherMachinesGoodbye) {
  Browser browser = FoundAt(kStart);

  EXPECT_TRUE(browser
                  .Receive(Goodbye(MakeInstance("render", "render-02", 5000)),
                           kOtherAddress, kStart + seconds(5))
                  .empty());

  EXPECT_EQ(ReadyAt(browser, kStart + seconds(5)), ExpectedCoordinator());
}

// The browser forgets a coordinator when the coordinator's records expire.
// With no goodbye, as when a coordinator fails, the browser keeps the
// coordinator for the TTL of its SRV record, 120 s.
TEST(BrowserTest, ForgetsACoordinatorWhoseRecordsExpire) {
  Browser browser = FoundAt(kStart);

  EXPECT_TRUE(browser.Poll(kStart + kSrvTtl - milliseconds(1)).empty());
  EXPECT_LE(browser.Deadline(), kStart + kSrvTtl);
  const std::vector<BrowseEvent> events = browser.Poll(kStart + kSrvTtl);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kExpired);
  EXPECT_EQ(events.at(0).coordinator, ExpectedCoordinator());
  EXPECT_FALSE(browser.Ready(kStart + kSrvTtl).has_value());
}

// A new announcement of the same coordinator renews its records. The
// coordinator lives one TTL from the last announcement heard.
TEST(BrowserTest, AnAnnouncementRenewsTheCoordinator) {
  Browser browser = FoundAt(kStart);
  const Clock::time_point renewed = kStart + seconds(100);

  EXPECT_TRUE(browser
                  .Receive(Announcement(RenderCoordinator()),
                           kCoordinatorAddress, renewed)
                  .empty());

  EXPECT_TRUE(browser.Poll(kStart + kSrvTtl).empty());
  EXPECT_TRUE(browser.Poll(renewed + kSrvTtl - milliseconds(1)).empty());
  EXPECT_EQ(browser.Poll(renewed + kSrvTtl).size(), 1U);
}

// Sends the browser's continuous queries from kStart until they are an hour
// apart. Returns a time just after the last query, when the next query is
// more than half an hour away.
Clock::time_point QueryUntilHourly(Browser& browser) {
  Clock::time_point now = browser.Deadline();
  while (now < kStart + hours(3)) {
    browser.Queried(now);
    now = browser.Deadline();
  }
  return now - hours(1) + milliseconds(1);
}

// The browser refreshes its coordinator at 80%, 85%, 90% and 95% of the
// records' TTL (section 5.2). So a coordinator that is still there answers
// before its records expire. Each refresh is at most 2% of the TTL late.
// No other query is due before the records expire. The test first queries
// until the continuous queries are an hour apart. So every query due within
// the TTL is a refresh.
TEST(BrowserTest, RefreshesTheCoordinatorAt80To95PercentOfItsTtl) {
  Browser browser("render", 7, kStart);
  const Clock::time_point heard = QueryUntilHourly(browser);
  ASSERT_EQ(browser
                .Receive(Announcement(RenderCoordinator()), kCoordinatorAddress,
                         heard)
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

// After a failure to connect, the browser offers the coordinator again
// after 1, 2, 4 and up to 30 seconds (ADR 0024). A failure comes, for
// example, from a failed coordinator whose announcement a cache still
// holds. The waits are short enough to join a coordinator that is only
// slow. They are long enough not to flood one that is gone.
TEST(BrowserTest, TriesToConnectAgainAfter1To30Seconds) {
  Browser browser = FoundAt(kStart);
  Clock::time_point now = kStart;
  for (const int wait : {1, 2, 4, 8, 16, 30, 30}) {
    ASSERT_EQ(ReadyAt(browser, now), ExpectedCoordinator()) << wait;
    browser.Failed(now);
    EXPECT_FALSE(
        browser.Ready(now + seconds(wait) - milliseconds(1)).has_value())
        << wait;
    EXPECT_LE(browser.Deadline(), now + seconds(wait)) << wait;
    now += seconds(wait);
    // The test keeps the coordinator's records alive, as the coordinator's
    // answers to the refreshes would.
    static_cast<void>(browser.Receive(Announcement(RenderCoordinator()),
                                      kCoordinatorAddress, now));
  }
  EXPECT_EQ(ReadyAt(browser, now), ExpectedCoordinator());
}

// The browser does not offer again a coordinator that refused the render
// node, while the coordinator is known. Such a coordinator, of another build
// of umbra for example, refuses the render node on every try. So the render
// node warns once per coordinator. The browser offers two coordinators at
// once:
//
// - the same coordinator, once it says goodbye and announces itself again,
//   as a coordinator restarted on another build does;
// - a new coordinator of the cluster.
TEST(BrowserTest, ACoordinatorThatRefusedIsNotOfferedAgain) {
  Browser browser = FoundAt(kStart);
  ASSERT_EQ(ReadyAt(browser, kStart), ExpectedCoordinator());
  browser.Refused();

  EXPECT_FALSE(browser.Ready(kStart + seconds(30)).has_value());
  static_cast<void>(browser.Receive(Announcement(RenderCoordinator()),
                                    kCoordinatorAddress, kStart + seconds(60)));
  EXPECT_FALSE(browser.Ready(kStart + seconds(60)).has_value());

  const Clock::time_point restarted = kStart + seconds(90);
  ASSERT_EQ(
      browser
          .Receive(Goodbye(RenderCoordinator()), kCoordinatorAddress, restarted)
          .size(),
      1U);
  static_cast<void>(browser.Receive(Announcement(RenderCoordinator()),
                                    kCoordinatorAddress, restarted));
  EXPECT_EQ(ReadyAt(browser, restarted), ExpectedCoordinator());

  browser.Refused();
  const Clock::time_point replaced = kStart + seconds(120);
  static_cast<void>(
      browser.Receive(Announcement(MakeInstance("render", "render-02", 5000)),
                      kOtherAddress, replaced));
  EXPECT_EQ(ReadyAt(browser, replaced).host, "render-02");
}

// The browser offers a new coordinator of the cluster at once. The new
// coordinator is on another host or port, and replaces the old one. The old
// coordinator failed 4 times. The wait after the new coordinator's first
// failure is back at 1 s, because the new coordinator had not failed.
TEST(BrowserTest, ANewCoordinatorIsTriedAtOnce) {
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
  const Coordinator fresh{
      .host = "render-02",
      .address = kOtherAddress,
      .port = 5000,
  };
  EXPECT_EQ(events.at(0).coordinator, fresh);
  EXPECT_EQ(ReadyAt(browser, now), fresh);
  EXPECT_EQ(ReadyAt(browser, now).address, kOtherAddress);
  browser.Failed(now);
  EXPECT_FALSE(browser.Ready(now + milliseconds(999)).has_value());
  EXPECT_EQ(ReadyAt(browser, now + seconds(1)), fresh);
}

// A coordinator heard from a second address is the same coordinator. A
// coordinator on two interfaces of the link is heard from two addresses.
// The host and the port name the coordinator. The browser does not find it
// again, and still reaches it at the address heard first.
TEST(BrowserTest, ACoordinatorHeardOnASecondAddressIsTheSame) {
  Browser browser = FoundAt(kStart);

  EXPECT_TRUE(browser
                  .Receive(Announcement(RenderCoordinator()), kSecondAddress,
                           kStart + seconds(1))
                  .empty());

  EXPECT_EQ(ReadyAt(browser, kStart + seconds(1)).address, kCoordinatorAddress);
}

// The browser offers a joined coordinator again only after the render node
// leaves it. While the render node renders for its coordinator, the
// browser offers nothing. Once the render node leaves, the browser offers
// the coordinator again a second later. That second is time enough to hear
// the goodbye of a coordinator that ended its run.
TEST(BrowserTest, AJoinedCoordinatorIsOfferedAgainOnlyAfterLeaving) {
  Browser browser = FoundAt(kStart);
  browser.Joined(ExpectedCoordinator());

  EXPECT_FALSE(browser.Ready(kStart + seconds(10)).has_value());

  const Clock::time_point left = kStart + seconds(20);
  browser.Left(left);
  EXPECT_FALSE(browser.Ready(left + milliseconds(999)).has_value());
  EXPECT_EQ(ReadyAt(browser, left + seconds(1)), ExpectedCoordinator());
}

// The browser offers the cluster's next coordinator after the joined one
// says goodbye. So a long-lived render node serves one run after another
// (ADR 0024). Here the joined coordinator ends its run and says goodbye.
// The next coordinator, on port 41300, is found and offered.
TEST(BrowserTest, ServesTheNextCoordinatorAfterAGoodbye) {
  Browser browser = FoundAt(kStart);
  browser.Joined(ExpectedCoordinator());
  ASSERT_EQ(browser
                .Receive(Goodbye(RenderCoordinator()), kCoordinatorAddress,
                         kStart + seconds(30))
                .size(),
            1U);

  const Clock::time_point next = kStart + seconds(40);
  const Instance successor = MakeInstance("render", "render-01", 41300);
  const std::vector<BrowseEvent> events =
      browser.Receive(Announcement(successor), kCoordinatorAddress, next);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
  EXPECT_EQ(ReadyAt(browser, next).port, 41300);
}

}  // namespace
}  // namespace umbra::discovery
