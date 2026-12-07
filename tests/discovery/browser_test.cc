// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the render node's half of discovery (see
// include/umbra/discovery/browser.h), the state machine that looks for the
// coordinator of the render node's cluster, keeps it while its records live,
// and says when to connect to it. It takes the time and the messages the
// render node hears as arguments, so each test plays the link: it builds a
// coordinator's announcement and goodbye with the bridge's encoders
// (include/umbra/ext/mdns/records.h), decodes them as the render node's socket
// would, and steps the time. No socket is opened and no test sleeps.
//
// The times checked are RFC 6762's, independent of the code: a first query
// 20 to 120 ms after the start, then queries one second apart and at least
// twice as far apart each time, up to an hour (section 5.2); refreshes of a
// record at 80%, 85%, 90% and 95% of its TTL, each up to 2% of it late
// (section 5.2); a cache that forgets a record at the end of its TTL, or at
// once on a goodbye (section 10.1). The SRV record of an announcement lives
// 120 s (section 10). The waits between tries to connect, 1, 2, 4 and up
// to 30 seconds, are ADR 0024's.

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

// The protocol version the render node of the tests speaks.
constexpr std::uint32_t kProtocol = 1;

// The TTL of an announced SRV record (RFC 6762, section 10).
constexpr seconds kSrvTtl{120};

// An arbitrary start, far from the clock's epoch.
const Clock::time_point kStart = Clock::time_point{} + hours(1);

// The coordinator's address, a second address of it on another interface,
// and another machine's.
constexpr Ipv4Address kCoordinatorAddress{.octets = {192, 168, 1, 7}};
constexpr Ipv4Address kSecondAddress{.octets = {10, 0, 0, 7}};
constexpr Ipv4Address kOtherAddress{.octets = {192, 168, 1, 8}};

// The instance of `cluster` served by `host` on `port`, whose TXT record
// gives `protocol`.
Instance MakeInstance(std::string cluster, std::string host, std::uint16_t port,
                      std::string protocol) {
  return {
      .service_type = std::string(kServiceType),
      .name = std::move(cluster),
      .host = std::move(host),
      .port = port,
      .addresses = {kCoordinatorAddress},
      .txt =
          {
              {.key = "proto", .value = std::move(protocol)},
              {.key = "umbra", .value = "0.1.0"},
          },
  };
}

// The coordinator of the cluster `render`, of the render node's protocol.
Instance RenderCoordinator() {
  return MakeInstance("render", "render-01", 41234, "1");
}

// `bytes`, as the socket that heard them decodes them; an empty query when
// either step fails, which fails the test.
Message Heard(const std::expected<std::vector<std::byte>, core::Error>& bytes) {
  EXPECT_TRUE(bytes.has_value());
  if (!bytes.has_value()) {
    return {};
  }
  std::expected<Message, core::Error> message = ext::mdns::Decode(*bytes);
  EXPECT_TRUE(message.has_value());
  return std::move(message).value_or(Message{});
}

// `instance`'s announcement, as heard.
Message Announcement(const Instance& instance) {
  return Heard(ext::mdns::EncodeAnnouncement(instance));
}

// `instance`'s goodbye, as heard.
Message Goodbye(const Instance& instance) {
  return Heard(ext::mdns::EncodeGoodbye(instance));
}

// The coordinator RenderCoordinator announces, as the render node finds it at
// kCoordinatorAddress.
Coordinator ExpectedCoordinator() {
  return {
      .host = "render-01",
      .address = kCoordinatorAddress,
      .port = 41234,
  };
}

// A browser of the cluster `render` that has found its coordinator at
// `now`, which is ready at once.
Browser FoundAt(Clock::time_point now) {
  Browser browser("render", kProtocol, 7, kStart);
  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(RenderCoordinator()), kCoordinatorAddress, now);
  EXPECT_EQ(events.size(), 1U);
  return browser;
}

// The coordinator `browser` offers at `now`, compared by host and port, or
// a coordinator with no host when it offers none.
Coordinator ReadyAt(const Browser& browser, Clock::time_point now) {
  return browser.Ready(now).value_or(Coordinator{});
}

// A render node asks the link at once, after a random 20 to 120 ms so that
// render nodes started together do not ask in step, then backs off: the first
// two queries are a second apart, each interval twice the one before,
// until they are an hour apart (section 5.2). A coordinator that starts
// later announces itself unsolicited, so slow queries lose nothing.
TEST(BrowserTest, QueriesBackOffFromOneSecondToAnHour) {
  Browser browser("render", kProtocol, 7, kStart);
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

// The first query's wait is drawn anew by each render node, within 20 to 120
// ms.
TEST(BrowserTest, FirstQueryWaitIsRandom) {
  std::vector<Clock::time_point> firsts;
  for (std::uint64_t seed = 0; seed < 16; ++seed) {
    const Browser browser("render", kProtocol, seed, kStart);
    firsts.push_back(browser.Deadline());
    EXPECT_GE(firsts.back(), kStart + milliseconds(20));
    EXPECT_LE(firsts.back(), kStart + milliseconds(120));
  }
  EXPECT_NE(std::ranges::min(firsts), std::ranges::max(firsts));
}

// The announcement of `render._umbra._tcp.local.` is the cluster's
// coordinator: its SRV record gives the host and port, and the source of
// the message is the address to connect to. It is ready at once.
TEST(BrowserTest, FindsTheCoordinatorOfItsCluster) {
  Browser browser("render", kProtocol, 7, kStart);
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

// Instance labels compare without regard to ASCII case (RFC 1034, section
// 3.1): the cluster `Render` is the cluster `render`.
TEST(BrowserTest, ClusterNamesIgnoreCase) {
  Browser browser("Render", kProtocol, 7, kStart);

  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(RenderCoordinator()), kCoordinatorAddress, kStart);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
}

// Several clusters share a network: a render node hears every announcement of
// `_umbra._tcp`, and ignores every coordinator but its own cluster's.
TEST(BrowserTest, IgnoresAnotherClustersCoordinator) {
  Browser browser("render", kProtocol, 7, kStart);

  EXPECT_TRUE(browser
                  .Receive(Announcement(MakeInstance("lighting", "render-02",
                                                     5000, "1")),
                           kOtherAddress, kStart)
                  .empty());

  EXPECT_FALSE(browser.Ready(kStart).has_value());
}

// Queries change nothing: the render node learns only from responses.
TEST(BrowserTest, IgnoresQueries) {
  Browser browser("render", kProtocol, 7, kStart);

  EXPECT_TRUE(browser
                  .Receive(Heard(ext::mdns::EncodeProbe(RenderCoordinator())),
                           kCoordinatorAddress, kStart)
                  .empty());

  EXPECT_FALSE(browser.Ready(kStart).has_value());
}

// A coordinator whose `proto` differs from the render node's speaks another
// protocol: the render node does not connect to it, and says so once per
// coordinator, for one warning rather than one per announcement (ADR 0024).
TEST(BrowserTest, ReportsAnotherProtocolOnceAndDoesNotConnect) {
  Browser browser("render", kProtocol, 7, kStart);
  const Message announcement =
      Announcement(MakeInstance("render", "render-01", 41234, "2"));

  const std::vector<BrowseEvent> first =
      browser.Receive(announcement, kCoordinatorAddress, kStart);
  const std::vector<BrowseEvent> again =
      browser.Receive(announcement, kCoordinatorAddress, kStart + seconds(1));

  ASSERT_EQ(first.size(), 1U);
  EXPECT_EQ(first.at(0).kind, BrowseEventKind::kMismatch);
  EXPECT_EQ(first.at(0).protocol, "2");
  EXPECT_EQ(first.at(0).coordinator, ExpectedCoordinator());
  EXPECT_TRUE(again.empty());
  EXPECT_FALSE(browser.Ready(kStart + seconds(1)).has_value());
}

// A coordinator that ends its run withdraws its records at a TTL of 0
// (section 10.1): the render node forgets it at once, rather than at the end of
// the TTL, and has no coordinator to connect to.
TEST(BrowserTest, ForgetsACoordinatorThatSaysGoodbye) {
  Browser browser = FoundAt(kStart);

  const std::vector<BrowseEvent> events = browser.Receive(
      Goodbye(RenderCoordinator()), kCoordinatorAddress, kStart + seconds(5));

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kWithdrawn);
  EXPECT_EQ(events.at(0).coordinator, ExpectedCoordinator());
  EXPECT_FALSE(browser.Ready(kStart + seconds(5)).has_value());
}

// A goodbye withdraws only the records of the machine that sends it: one
// for the cluster's name from another host and port, such as an old
// coordinator's, leaves the one the render node keeps.
TEST(BrowserTest, KeepsItsCoordinatorOnAnotherMachinesGoodbye) {
  Browser browser = FoundAt(kStart);

  EXPECT_TRUE(
      browser
          .Receive(Goodbye(MakeInstance("render", "render-02", 5000, "1")),
                   kOtherAddress, kStart + seconds(5))
          .empty());

  EXPECT_EQ(ReadyAt(browser, kStart + seconds(5)), ExpectedCoordinator());
}

// Without a goodbye, as when a coordinator fails, the render node keeps the
// coordinator for the TTL of its SRV record, 120 s, and forgets it then.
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

// A new announcement of the same coordinator renews its records: it lives
// a TTL from the last one heard.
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

// The render node sends its continuous queries until they are an hour apart,
// from kStart; returns the time after the last, with the next one more
// than half an hour away.
Clock::time_point QueryUntilHourly(Browser& browser) {
  Clock::time_point now = browser.Deadline();
  while (now < kStart + hours(3)) {
    browser.Queried(now);
    now = browser.Deadline();
  }
  return now - hours(1) + milliseconds(1);
}

// So that a coordinator still there answers before its records expire, a
// render node asks again at 80%, 85%, 90% and 95% of their TTL, each up to 2%
// of the TTL late (section 5.2), and not again before they expire. The browser
// is first queried until its continuous queries are an hour apart, so that
// every query due in the TTL is a refresh.
TEST(BrowserTest, RefreshesTheCoordinatorAt80To95PercentOfItsTtl) {
  Browser browser("render", kProtocol, 7, kStart);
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

// A render node that cannot connect, as to a failed coordinator whose
// announcement a cache still holds, tries again after 1, 2, 4 and up to 30
// seconds (ADR 0024): fast enough to join a coordinator that was only
// slow, without flooding one that is gone.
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
    // Keep the coordinator's records alive, as its answers to the render node's
    // refreshes would.
    static_cast<void>(browser.Receive(Announcement(RenderCoordinator()),
                                      kCoordinatorAddress, now));
  }
  EXPECT_EQ(ReadyAt(browser, now), ExpectedCoordinator());
}

// A coordinator that refuses the render node at the handshake, as one of
// another build of umbra, would refuse it on every try, so it is not
// offered again while it is known; the render node's warning
// is then once per coordinator. A new coordinator of the cluster is tried
// at once, and so is the same one once it said goodbye and announced
// itself again, as a coordinator restarted on another build would.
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
  static_cast<void>(browser.Receive(
      Announcement(MakeInstance("render", "render-02", 5000, "1")),
      kOtherAddress, replaced));
  EXPECT_EQ(ReadyAt(browser, replaced).host, "render-02");
}

// A new coordinator of the cluster, on another host or port, replaces the
// old one and is tried at once, with the wait after a failure back at 1 s:
// it has not failed yet.
TEST(BrowserTest, ANewCoordinatorIsTriedAtOnce) {
  Browser browser = FoundAt(kStart);
  Clock::time_point now = kStart;
  for (int i = 0; i < 4; ++i) {
    browser.Failed(now);
  }
  now += seconds(1);

  const std::vector<BrowseEvent> events = browser.Receive(
      Announcement(MakeInstance("render", "render-02", 5000, "1")),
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

// A coordinator on two interfaces of the link is heard from two addresses.
// It is one coordinator, named by its host and port, still reached at the
// address first heard, and not found again.
TEST(BrowserTest, ACoordinatorHeardOnASecondAddressIsTheSame) {
  Browser browser = FoundAt(kStart);

  EXPECT_TRUE(browser
                  .Receive(Announcement(RenderCoordinator()), kSecondAddress,
                           kStart + seconds(1))
                  .empty());

  EXPECT_EQ(ReadyAt(browser, kStart + seconds(1)).address, kCoordinatorAddress);
}

// A render node that has joined its coordinator holds it and is offered nothing
// while it renders for it; once it leaves, the coordinator is offered
// again a second later, time enough to hear the goodbye of one that ended
// its run.
TEST(BrowserTest, AJoinedCoordinatorIsOfferedAgainOnlyAfterLeaving) {
  Browser browser = FoundAt(kStart);
  browser.Joined(ExpectedCoordinator());

  EXPECT_FALSE(browser.Ready(kStart + seconds(10)).has_value());

  const Clock::time_point left = kStart + seconds(20);
  browser.Left(left);
  EXPECT_FALSE(browser.Ready(left + milliseconds(999)).has_value());
  EXPECT_EQ(ReadyAt(browser, left + seconds(1)), ExpectedCoordinator());
}

// The coordinator a render node joined ends its run and says goodbye; the next
// coordinator of the cluster is found and offered, so a long-lived render node
// serves one run after another (ADR 0024).
TEST(BrowserTest, ServesTheNextCoordinatorAfterAGoodbye) {
  Browser browser = FoundAt(kStart);
  browser.Joined(ExpectedCoordinator());
  ASSERT_EQ(browser
                .Receive(Goodbye(RenderCoordinator()), kCoordinatorAddress,
                         kStart + seconds(30))
                .size(),
            1U);

  const Clock::time_point next = kStart + seconds(40);
  const Instance successor = MakeInstance("render", "render-01", 41300, "1");
  const std::vector<BrowseEvent> events =
      browser.Receive(Announcement(successor), kCoordinatorAddress, next);

  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events.at(0).kind, BrowseEventKind::kFound);
  EXPECT_EQ(ReadyAt(browser, next).port, 41300);
}

}  // namespace
}  // namespace umbra::discovery
