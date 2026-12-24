// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a coordinator node claims the name of its cluster on the network,
// announces it, and answers the queries for it. The code under test is the
// responder, a state machine
// (include/umbra/network/discovery/responder.h explains the claim).
//
// The responder takes the time and the messages that it hears as arguments. So
// each test plays the part of the link, the local network with its other
// machines:
//
// 1. The test builds messages with the bridge's encoders
//    (include/umbra/base/bridge/mdns/records.h).
// 2. The test decodes them as the coordinator node's socket would.
// 3. The test steps the time from one deadline to the next.
//
// No test opens a socket, and no test sleeps.
//
// The times that the tests check come from RFC 6762, not from the code:
//
// - A claim starts with a random wait of 0 to 250 ms (section 8.1).
// - Three probes go 250 ms apart, and an answer has 250 ms more to come
//   (section 8.1).
// - Two announcements go one second apart (section 8.3).
// - An answer to a shared question waits 20 to 120 ms (section 6).
// - An answer to a unique question goes at once (section 6).
// - Two answers go at least a second apart, or 250 ms apart in defense
//   against a probe (section 6).
// - A query that already knows the answer gets none (section 7.1).
//
// ADR 0024 decides that a coordinator node whose name is taken refuses to
// start. The coordinator node does not take another name.

#include "umbra/network/discovery/responder.h"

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

using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::base::bridge::mdns::Instance;
using ::umbra::base::bridge::mdns::Message;
using ::umbra::base::bridge::mdns::MessageKind;
using ::umbra::base::bridge::mdns::PtrData;
using ::umbra::base::bridge::mdns::RecordType;
using ::umbra::base::bridge::mdns::Section;
using ::umbra::base::identity::HostName;
using ::umbra::base::identity::Ipv4Address;
using ::umbra::base::identity::Port;

// The name every instance of the tests claims: the cluster `render`.
constexpr std::string_view kInstanceName = "render._umbra._tcp.local.";

// The start of every test, an arbitrary time far from the clock's epoch.
const Clock::time_point kStart = Clock::time_point{} + std::chrono::hours(1);

// The coordinator node's address.
constexpr Ipv4Address kOwnAddress{.octets = {192, 168, 1, 7}};

// The address of a rival on the same link.
constexpr Ipv4Address kRivalAddress{.octets = {192, 168, 1, 8}};

// Returns the instance of the cluster `render` that `host` serves on
// `port`. Its TXT record is the one a coordinator node announces.
Instance RenderInstance(std::string host, std::uint16_t port) {
  return {
      .service_type = std::string(kServiceType),
      .name = "render",
      .host = HostName(std::move(host)),
      .port = Port{port},
      .addresses = {},
      .txt = {{.key = "version", .value = "0.1.0"}},
  };
}

// Returns the coordinator node's own instance.
Instance OwnInstance() { return RenderInstance("render-01", 41234); }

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

// Returns a query of one question, for the record of `type` at `name`.
Message Question(std::string name, RecordType type) {
  return {
      .kind = MessageKind::kQuery,
      .questions = {{.name = std::move(name), .type = type}},
      .records = {},
  };
}

// One message the responder sent, and when.
struct Sent {
  // The time at which Poll returns the message.
  Clock::time_point at;
  // The kind of the message.
  Outgoing kind = Outgoing::kProbe;
};

// Steps `responder` from deadline to deadline while the deadline is before
// `until`. At each deadline, it polls until nothing more is due. Returns
// what the responder sends.
std::vector<Sent> RunUntil(Responder& responder, Clock::time_point until) {
  std::vector<Sent> sent;
  for (Clock::time_point now = responder.Deadline(); now < until;
       now = responder.Deadline()) {
    while (const std::optional<Outgoing> kind = responder.Poll(now)) {
      sent.push_back({.at = now, .kind = *kind});
    }
  }
  return sent;
}

// A responder that has probed and announced, with every message it sent.
// The last message is the last announcement.
struct Announced {
  // The responder, in kAnnounced.
  Responder responder;
  // The messages that the responder sent to reach kAnnounced.
  std::vector<Sent> sent;
};

// Claims the coordinator node's own instance from kStart until it has
// announced.
Announced Announce(std::uint64_t seed) {
  Announced announced{
      .responder = Responder(OwnInstance(), seed, kStart),
      .sent = {},
  };
  announced.sent = RunUntil(announced.responder, kStart + seconds(10));
  EXPECT_EQ(announced.responder.state(), ResponderState::kAnnounced);
  EXPECT_FALSE(announced.sent.empty());
  return announced;
}

// Returns the time of the responder's last message. The limit on the rate
// of answers counts from that time.
Clock::time_point LastSent(const Announced& announced) {
  return announced.sent.empty() ? kStart : announced.sent.back().at;
}

// The responder claims its name in the order that RFC 6762 gives:
//
// 1. The responder waits a random time of at most 250 ms, so that machines
//    powered on together do not probe in step (section 8.1).
// 2. The responder sends three probes a quarter of a second apart.
// 3. A quarter of a second after the last probe, with no answer, the name
//    is the responder's own.
// 4. The responder announces the name twice, a second apart, so that a
//    cache that loses one announcement still learns it (section 8.3).
// 5. The responder is then quiet until someone asks.
TEST(ResponderTest, ProbesThreeTimesThenAnnouncesTwice) {
  Responder responder(OwnInstance(), 7, kStart);
  EXPECT_EQ(responder.state(), ResponderState::kProbing);
  const Clock::time_point first = responder.Deadline();
  EXPECT_GE(first, kStart);
  EXPECT_LE(first, kStart + milliseconds(250));

  const std::vector<Sent> sent = RunUntil(responder, kStart + seconds(10));

  ASSERT_EQ(sent.size(), 5U);
  for (std::size_t i = 0; i < 3; ++i) {
    EXPECT_EQ(sent.at(i).kind, Outgoing::kProbe);
    EXPECT_EQ(sent.at(i).at,
              first + (static_cast<milliseconds::rep>(i) * milliseconds(250)));
  }
  EXPECT_EQ(sent.at(3).kind, Outgoing::kAnnouncement);
  EXPECT_EQ(sent.at(3).at, first + milliseconds(750));
  EXPECT_EQ(sent.at(4).kind, Outgoing::kAnnouncement);
  EXPECT_EQ(sent.at(4).at, first + milliseconds(1750));
  EXPECT_EQ(responder.state(), ResponderState::kAnnounced);
  EXPECT_EQ(responder.Deadline(), Clock::time_point::max());
  EXPECT_FALSE(responder.conflict().has_value());
}

// Each responder draws its own wait before the first probe, from 0 to
// 250 ms (section 8.1). So two coordinator nodes started at the same instant
// rarely probe in step. Responders of 16 seeds do not all draw the same
// wait.
TEST(ResponderTest, FirstProbeWaitIsRandomWithinAQuarterSecond) {
  std::vector<Clock::time_point> firsts;
  for (std::uint64_t seed = 0; seed < 16; ++seed) {
    const Responder responder(OwnInstance(), seed, kStart);
    firsts.push_back(responder.Deadline());
    EXPECT_GE(firsts.back(), kStart);
    EXPECT_LE(firsts.back(), kStart + milliseconds(250));
  }
  EXPECT_NE(std::ranges::min(firsts), std::ranges::max(firsts));
}

// The responder ignores its own probe. The system loops a machine's
// multicast back to the machine, so the coordinator node hears its own probes.
// A probe of exactly the responder's records is the responder's own. Such a
// probe does not delay the claim, or a coordinator node would never claim a
// name.
TEST(ResponderTest, IgnoresItsOwnProbe) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);

  EXPECT_FALSE(
      responder
          .Receive(Heard(base::bridge::mdns::EncodeProbe(OwnInstance())),
                   kOwnAddress, first)
          .has_value());

  const std::vector<Sent> sent = RunUntil(responder, kStart + seconds(10));
  ASSERT_EQ(sent.size(), 4U);
  EXPECT_EQ(sent.at(0).at, first + milliseconds(250));
  EXPECT_EQ(sent.at(2).kind, Outgoing::kAnnouncement);
  EXPECT_EQ(sent.at(2).at, first + milliseconds(750));
}

// The responder refuses a name that another machine holds, because a
// cluster has at most one coordinator node (ADR 0024). Here another machine
// responds with a record of the name while the coordinator node probes. The
// coordinator node then sends nothing more, and refuses to start. It names the
// machine that answered. Another name would split the cluster's render
// nodes between two coordinator nodes.
TEST(ResponderTest, RefusesANameAlreadyTaken) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);

  const std::optional<Rival> rival =
      responder.Receive(Heard(base::bridge::mdns::EncodeAnnouncement(
                            RenderInstance("render-02", 5000))),
                        kRivalAddress, first + milliseconds(10));

  ASSERT_TRUE(rival.has_value());
  EXPECT_EQ(rival.value_or(Rival{}).host, HostName("render-02"));
  EXPECT_EQ(rival.value_or(Rival{}).address, kRivalAddress);
  EXPECT_EQ(responder.state(), ResponderState::kConflict);
  EXPECT_EQ(responder.conflict(), rival);
  EXPECT_EQ(Describe(rival.value_or(Rival{})), "render-02 (192.168.1.8)");
  EXPECT_EQ(responder.Deadline(), Clock::time_point::max());
  EXPECT_FALSE(responder.Poll(first + seconds(10)).has_value());
}

// A goodbye withdraws a name and does not take it. The records of a failed
// or finished coordinator node at a TTL of 0 claim nothing. So a new
// coordinator node still takes the name.
TEST(ResponderTest, AGoodbyeDoesNotTakeTheName) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);

  EXPECT_FALSE(responder
                   .Receive(Heard(base::bridge::mdns::EncodeGoodbye(
                                RenderInstance("render-02", 5000))),
                            kRivalAddress, first + milliseconds(10))
                   .has_value());

  RunUntil(responder, kStart + seconds(10));
  EXPECT_EQ(responder.state(), ResponderState::kAnnounced);
}

// A responder that loses a simultaneous probe probes again a second later.
// Two machines that probe for one name at once hear each other's probes.
// Probes are queries, not responses. The machines break the tie by
// comparing their proposed records as unsigned bytes (section 8.2). The
// comparison goes this way:
//
// 1. Sorted by type, the TXT record (16) comes before the SRV record (33).
// 2. The TXT records are equal, so the SRV data decides.
// 3. After a priority and a weight of 0, the next two bytes of the SRV data
//    are the port, its high byte first.
//
// A rival on port 41235 is later than the coordinator node's 41234, and wins.
// The coordinator node waits a second, then sends its three probes again.
TEST(ResponderTest, LosingASimultaneousProbeProbesAgainASecondLater) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);
  const Clock::time_point heard = first + milliseconds(100);

  EXPECT_FALSE(responder
                   .Receive(Heard(base::bridge::mdns::EncodeProbe(
                                RenderInstance("render-01", 41235))),
                            kRivalAddress, heard)
                   .has_value());

  EXPECT_EQ(responder.state(), ResponderState::kProbing);
  const std::vector<Sent> sent = RunUntil(responder, kStart + seconds(10));
  ASSERT_EQ(sent.size(), 5U);
  for (std::size_t i = 0; i < 3; ++i) {
    EXPECT_EQ(sent.at(i).kind, Outgoing::kProbe);
    EXPECT_EQ(sent.at(i).at,
              heard + seconds(1) +
                  (static_cast<milliseconds::rep>(i) * milliseconds(250)));
  }
  EXPECT_EQ(sent.at(3).kind, Outgoing::kAnnouncement);
}

// A responder that wins a simultaneous probe goes on probing, as if it had
// heard nothing. A rival on port 41233 is earlier than the coordinator node's
// 41234, so the coordinator node wins.
TEST(ResponderTest, WinningASimultaneousProbeGoesOn) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);

  EXPECT_FALSE(responder
                   .Receive(Heard(base::bridge::mdns::EncodeProbe(
                                RenderInstance("render-01", 41233))),
                            kRivalAddress, first + milliseconds(100))
                   .has_value());

  const std::vector<Sent> sent = RunUntil(responder, kStart + seconds(10));
  ASSERT_EQ(sent.size(), 4U);
  EXPECT_EQ(sent.at(0).at, first + milliseconds(250));
  EXPECT_EQ(sent.at(2).kind, Outgoing::kAnnouncement);
  EXPECT_EQ(sent.at(2).at, first + milliseconds(750));
}

// The responder answers a query of the service after a random 20 to
// 120 ms (section 6). A render node asks for the PTR records of
// `_umbra._tcp.local.`. Every coordinator node on the link shares that name.
// The random wait keeps the coordinator nodes' answers from colliding.
TEST(ResponderTest, AnswersAServiceQueryAfter20To120Milliseconds) {
  Announced announced = Announce(7);
  const Clock::time_point asked = LastSent(announced) + seconds(5);

  EXPECT_FALSE(
      announced.responder
          .Receive(Heard(base::bridge::mdns::EncodeQuery(kServiceType)),
                   kRivalAddress, asked)
          .has_value());

  const Clock::time_point due = announced.responder.Deadline();
  EXPECT_GE(due, asked + milliseconds(20));
  EXPECT_LE(due, asked + milliseconds(120));
  EXPECT_FALSE(announced.responder.Poll(asked).has_value());
  EXPECT_EQ(announced.responder.Poll(due), Outgoing::kAnnouncement);
  EXPECT_FALSE(announced.responder.Poll(due).has_value());
  EXPECT_EQ(announced.responder.Deadline(), Clock::time_point::max());
}

// The responder answers a query of its instance at once (section 6). The
// SRV and TXT records of `render._umbra._tcp.local.` belong to the
// coordinator node alone. So the answer has no collision to avoid.
TEST(ResponderTest, AnswersAnInstanceQueryAtOnce) {
  Announced announced = Announce(7);
  const Clock::time_point asked = LastSent(announced) + seconds(5);

  static_cast<void>(announced.responder.Receive(
      Question(std::string(kInstanceName), RecordType::kSrv), kRivalAddress,
      asked));

  EXPECT_EQ(announced.responder.Deadline(), asked);
  EXPECT_EQ(announced.responder.Poll(asked), Outgoing::kAnnouncement);
}

// The responder multicasts a record no more than once per second
// (section 6). A query comes 300 ms after an announcement. The responder
// answers it a second after the announcement, not before.
TEST(ResponderTest, AnswersNoMoreThanOnceASecond) {
  Announced announced = Announce(7);
  const Clock::time_point last = LastSent(announced);
  const Clock::time_point asked = last + milliseconds(300);

  static_cast<void>(announced.responder.Receive(
      Question(std::string(kInstanceName), RecordType::kAny), kRivalAddress,
      asked));

  EXPECT_EQ(announced.responder.Deadline(), last + seconds(1));
  EXPECT_FALSE(announced.responder.Poll(last + seconds(1) - milliseconds(1))
                   .has_value());
  EXPECT_EQ(announced.responder.Poll(last + seconds(1)),
            Outgoing::kAnnouncement);
}

// The responder answers a probe of its own name within 250 ms, not a
// second (section 6). The prober must hear the answer before its own
// probing ends. Otherwise the prober takes the name too.
TEST(ResponderTest, DefendsItsNameAgainstAProbeWithinAQuarterSecond) {
  Announced announced = Announce(7);
  const Clock::time_point last = LastSent(announced);
  const Clock::time_point probed = last + milliseconds(100);

  static_cast<void>(announced.responder.Receive(
      Heard(base::bridge::mdns::EncodeProbe(RenderInstance("render-02", 5000))),
      kRivalAddress, probed));

  EXPECT_EQ(announced.responder.Deadline(), last + milliseconds(250));
  EXPECT_EQ(announced.responder.Poll(last + milliseconds(250)),
            Outgoing::kAnnouncement);
}

// Returns a query for the PTR records of `_umbra._tcp.local.` that lists a
// known answer (section 7.1). The known answer is the PTR record that
// points at the instance, with `ttl` left. The full TTL of the record is
// 4500 s.
Message QueryKnowing(std::chrono::seconds ttl) {
  Message query = Question(std::string(kServiceType), RecordType::kPtr);
  query.records.push_back({
      .section = Section::kAnswer,
      .name = std::string(kServiceType),
      .ttl = ttl,
      .data = PtrData{.target = std::string(kInstanceName)},
  });
  return query;
}

// The responder does not answer a query that already knows the answer
// (known-answer suppression, section 7.1). The query lists the
// coordinator node's PTR record among its known answers, with its full TTL
// left. An answer would only load the link.
TEST(ResponderTest, DoesNotAnswerAQueryThatKnowsTheAnswer) {
  Announced announced = Announce(7);
  const Clock::time_point asked = LastSent(announced) + seconds(5);

  static_cast<void>(announced.responder.Receive(QueryKnowing(seconds(4500)),
                                                kRivalAddress, asked));

  EXPECT_EQ(announced.responder.Deadline(), Clock::time_point::max());
  EXPECT_FALSE(announced.responder.Poll(asked + seconds(1)).has_value());
}

// The responder answers a query whose known answer is stale. A known
// answer with less than half its TTL left, here 2000 s of 4500 s, is about
// to expire from the asker's cache. So the coordinator node answers to refresh
// it.
TEST(ResponderTest, AnswersAQueryWhoseKnownAnswerIsStale) {
  Announced announced = Announce(7);
  const Clock::time_point asked = LastSent(announced) + seconds(5);

  static_cast<void>(announced.responder.Receive(QueryKnowing(seconds(2000)),
                                                kRivalAddress, asked));

  const Clock::time_point due = announced.responder.Deadline();
  EXPECT_LE(due, asked + milliseconds(120));
  EXPECT_EQ(announced.responder.Poll(due), Outgoing::kAnnouncement);
}

// The responder ignores its own announcement. The coordinator node hears its
// own announcements looped back. Records equal to its own are no conflict,
// and need no answer.
TEST(ResponderTest, IgnoresItsOwnAnnouncement) {
  Announced announced = Announce(7);
  const Clock::time_point heard = LastSent(announced) + milliseconds(1);

  EXPECT_FALSE(
      announced.responder
          .Receive(Heard(base::bridge::mdns::EncodeAnnouncement(OwnInstance())),
                   kOwnAddress, heard)
          .has_value());

  EXPECT_EQ(announced.responder.Deadline(), Clock::time_point::max());
}

// The responder defends its name once against a rival's announcement. A
// machine that announces the name with other records, after the
// coordinator node, is a conflict (section 9). The coordinator node handles it
// this way:
//
// 1. The coordinator node reports the rival once, for a warning.
// 2. The coordinator node announces again at once. So the render nodes hear
//    it last, and go by its records rather than the rival's.
// 3. The coordinator node does not answer later announcements of the same
//    rival. Otherwise two coordinator nodes would announce at each other
//    without end.
TEST(ResponderTest, DefendsAgainstARivalAnnouncementOnce) {
  Announced announced = Announce(7);
  const Clock::time_point heard = LastSent(announced) + seconds(5);
  const Message rival_announcement =
      Heard(base::bridge::mdns::EncodeAnnouncement(
          RenderInstance("render-02", 5000)));

  const std::optional<Rival> rival =
      announced.responder.Receive(rival_announcement, kRivalAddress, heard);

  ASSERT_TRUE(rival.has_value());
  EXPECT_EQ(rival.value_or(Rival{}).host, HostName("render-02"));
  EXPECT_EQ(announced.responder.state(), ResponderState::kAnnounced);
  EXPECT_EQ(announced.responder.Poll(heard), Outgoing::kAnnouncement);

  EXPECT_FALSE(
      announced.responder
          .Receive(rival_announcement, kRivalAddress, heard + seconds(5))
          .has_value());
  EXPECT_EQ(announced.responder.Deadline(), Clock::time_point::max());
}

}  // namespace
}  // namespace umbra::network::discovery
