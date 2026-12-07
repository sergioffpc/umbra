// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the coordinator's half of discovery (see
// include/umbra/discovery/responder.h), the state machine that claims the
// name of a cluster on the link, announces it and answers the queries for
// it. It takes the time and the messages it hears as arguments, so each
// test plays the link: it builds messages with the bridge's encoders
// (include/umbra/ext/mdns/records.h), decodes them as the coordinator's
// socket would, and steps the time from one deadline to the next. No
// socket is opened and no test sleeps.
//
// The times checked are RFC 6762's, independent of the code: a random wait
// of 0 to 250 ms, three probes 250 ms apart and 250 ms more for an answer
// (section 8.1); two announcements one second apart (section 8.3); answers
// to a shared question after 20 to 120 ms, to a unique one at once, never
// two within a second, or 250 ms when defending against a probe (sections 6
// and 6.2); and no answer to a query that already knows it (section 7.1).
// That a coordinator whose name is taken refuses to start, rather than
// take another name, is ADR 0024's
// decision.

#include "umbra/discovery/responder.h"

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

#include "umbra/core/error.h"
#include "umbra/discovery/cluster.h"
#include "umbra/ext/mdns/records.h"

namespace umbra::discovery {
namespace {

using std::chrono::milliseconds;
using std::chrono::seconds;
using ::umbra::ext::mdns::Instance;
using ::umbra::ext::mdns::Ipv4Address;
using ::umbra::ext::mdns::Message;
using ::umbra::ext::mdns::MessageKind;
using ::umbra::ext::mdns::PtrData;
using ::umbra::ext::mdns::RecordType;
using ::umbra::ext::mdns::Section;

// The name every instance of the tests claims: the cluster `render`.
constexpr std::string_view kInstanceName = "render._umbra._tcp.local.";

// An arbitrary start, far from the clock's epoch.
const Clock::time_point kStart = Clock::time_point{} + std::chrono::hours(1);

// The coordinator's address, and a rival's on the same link.
constexpr Ipv4Address kOwnAddress{.octets = {192, 168, 1, 7}};
constexpr Ipv4Address kRivalAddress{.octets = {192, 168, 1, 8}};

// The instance of the cluster `render` served by `host` on `port`, with the
// TXT record a coordinator announces.
Instance RenderInstance(std::string host, std::uint16_t port) {
  return {
      .service_type = std::string(kServiceType),
      .name = "render",
      .host = std::move(host),
      .port = port,
      .addresses = {},
      .txt =
          {
              {.key = "proto", .value = "1"},
              {.key = "umbra", .value = "0.1.0"},
          },
  };
}

// The coordinator's own instance.
Instance OwnInstance() { return RenderInstance("render-01", 41234); }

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

// A query of one question, for `name` of `type`.
Message Question(std::string name, RecordType type) {
  return {
      .kind = MessageKind::kQuery,
      .questions = {{.name = std::move(name), .type = type}},
      .records = {},
  };
}

// One message the responder sent, and when.
struct Sent {
  // When Poll returned it.
  Clock::time_point at;
  // What it was.
  Outgoing kind = Outgoing::kProbe;
};

// Steps `responder` from deadline to deadline, polling at each until
// nothing more is due, while the deadline is before `until`; returns what
// it sent.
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

// A responder that has probed and announced, with every message it sent;
// the last announcement is the last message.
struct Announced {
  // The responder, in kAnnounced.
  Responder responder;
  // What it sent to get there.
  std::vector<Sent> sent;
};

// Claims the coordinator's own instance from kStart until it has announced.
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

// When the responder last sent, which the rate of answers counts from.
Clock::time_point LastSent(const Announced& announced) {
  return announced.sent.empty() ? kStart : announced.sent.back().at;
}

// A coordinator claims its name in the order RFC 6762 gives: three probes a
// quarter of a second apart, after a random wait of at most 250 ms so that
// machines powered on together do not probe in step (section 8.1); then,
// once a quarter of a second has passed after the last with no answer, the
// name is its own and it announces it twice, a second apart, so that a
// cache that loses one still learns it (section 8.3). Then it is quiet
// until someone asks.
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

// The wait before the first probe is drawn anew by each machine, so two
// coordinators started at the same instant rarely probe in step; every
// draw stays within section 8.1's 0 to 250 ms.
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

// The system loops a machine's multicast back to it, so the coordinator
// hears its own probes. A probe proposing exactly its own records is its
// own and must not delay it, or a coordinator would never claim a name.
TEST(ResponderTest, IgnoresItsOwnProbe) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);

  EXPECT_FALSE(responder
                   .Receive(Heard(ext::mdns::EncodeProbe(OwnInstance())),
                            kOwnAddress, first)
                   .has_value());

  const std::vector<Sent> sent = RunUntil(responder, kStart + seconds(10));
  ASSERT_EQ(sent.size(), 4U);
  EXPECT_EQ(sent.at(0).at, first + milliseconds(250));
  EXPECT_EQ(sent.at(2).kind, Outgoing::kAnnouncement);
  EXPECT_EQ(sent.at(2).at, first + milliseconds(750));
}

// A cluster has at most one coordinator. Another machine's response with a
// record of the name while the coordinator probes means the name is taken:
// the coordinator sends nothing more, and refuses to start, naming the
// machine that answered, rather than take another name and split the
// cluster's render nodes between two coordinators (ADR 0024).
TEST(ResponderTest, RefusesANameAlreadyTaken) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);

  const std::optional<Rival> rival = responder.Receive(
      Heard(ext::mdns::EncodeAnnouncement(RenderInstance("render-02", 5000))),
      kRivalAddress, first + milliseconds(10));

  ASSERT_TRUE(rival.has_value());
  EXPECT_EQ(rival.value_or(Rival{}).host, "render-02");
  EXPECT_EQ(rival.value_or(Rival{}).address, kRivalAddress);
  EXPECT_EQ(responder.state(), ResponderState::kConflict);
  EXPECT_EQ(responder.conflict(), rival);
  EXPECT_EQ(Describe(rival.value_or(Rival{})), "render-02 (192.168.1.8)");
  EXPECT_EQ(responder.Deadline(), Clock::time_point::max());
  EXPECT_FALSE(responder.Poll(first + seconds(10)).has_value());
}

// A goodbye withdraws a name: a failed or finished coordinator's records at
// a TTL of 0 claim nothing, so a new coordinator still takes the name.
TEST(ResponderTest, AGoodbyeDoesNotTakeTheName) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);

  EXPECT_FALSE(responder
                   .Receive(Heard(ext::mdns::EncodeGoodbye(
                                RenderInstance("render-02", 5000))),
                            kRivalAddress, first + milliseconds(10))
                   .has_value());

  RunUntil(responder, kStart + seconds(10));
  EXPECT_EQ(responder.state(), ResponderState::kAnnounced);
}

// Two machines probing for one name at once hear each other's probes,
// queries and not responses, and break the tie by comparing the records
// they propose as unsigned bytes (section 8.2). Sorted by type, the TXT
// record (16) comes before the SRV (33); with equal TXT records, the SRV
// data decides, and after a priority and weight of 0 its next bytes are
// the port, big-endian. A rival on port 41235 is later than the
// coordinator's 41234 and wins: the coordinator waits a second and probes
// again, three times, from the start.
TEST(ResponderTest, LosingASimultaneousProbeProbesAgainASecondLater) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);
  const Clock::time_point heard = first + milliseconds(100);

  EXPECT_FALSE(responder
                   .Receive(Heard(ext::mdns::EncodeProbe(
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

// The other side of the tie: a rival on port 41233 is earlier, so the
// coordinator wins and goes on probing as if it had heard nothing.
TEST(ResponderTest, WinningASimultaneousProbeGoesOn) {
  Responder responder(OwnInstance(), 7, kStart);
  const Clock::time_point first = responder.Deadline();
  ASSERT_EQ(responder.Poll(first), Outgoing::kProbe);

  EXPECT_FALSE(responder
                   .Receive(Heard(ext::mdns::EncodeProbe(
                                RenderInstance("render-01", 41233))),
                            kRivalAddress, first + milliseconds(100))
                   .has_value());

  const std::vector<Sent> sent = RunUntil(responder, kStart + seconds(10));
  ASSERT_EQ(sent.size(), 4U);
  EXPECT_EQ(sent.at(0).at, first + milliseconds(250));
  EXPECT_EQ(sent.at(2).kind, Outgoing::kAnnouncement);
  EXPECT_EQ(sent.at(2).at, first + milliseconds(750));
}

// A render node asks for the PTR records of `_umbra._tcp.local.`, which every
// coordinator on the link shares. So that their answers do not collide,
// each waits a random 20 to 120 ms before it answers (section 6).
TEST(ResponderTest, AnswersAServiceQueryAfter20To120Milliseconds) {
  Announced announced = Announce(7);
  const Clock::time_point asked = LastSent(announced) + seconds(5);

  EXPECT_FALSE(announced.responder
                   .Receive(Heard(ext::mdns::EncodeQuery(kServiceType)),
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

// The SRV and TXT records of `render._umbra._tcp.local.` are the
// coordinator's alone, so a question for them is answered at once, with no
// collision to avoid (section 6).
TEST(ResponderTest, AnswersAnInstanceQueryAtOnce) {
  Announced announced = Announce(7);
  const Clock::time_point asked = LastSent(announced) + seconds(5);

  static_cast<void>(announced.responder.Receive(
      Question(std::string(kInstanceName), RecordType::kSrv), kRivalAddress,
      asked));

  EXPECT_EQ(announced.responder.Deadline(), asked);
  EXPECT_EQ(announced.responder.Poll(asked), Outgoing::kAnnouncement);
}

// A responder multicasts a record no more than once a second (section
// 6.2): a query that comes right after an announcement is answered once a
// second has passed since it, not before.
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

// A probe for a name the coordinator owns is answered within 250 ms, not a
// second: the prober must hear the answer before its own probing ends
// (section 6.2), or it would take the name too.
TEST(ResponderTest, DefendsItsNameAgainstAProbeWithinAQuarterSecond) {
  Announced announced = Announce(7);
  const Clock::time_point last = LastSent(announced);
  const Clock::time_point probed = last + milliseconds(100);

  static_cast<void>(announced.responder.Receive(
      Heard(ext::mdns::EncodeProbe(RenderInstance("render-02", 5000))),
      kRivalAddress, probed));

  EXPECT_EQ(announced.responder.Deadline(), last + milliseconds(250));
  EXPECT_EQ(announced.responder.Poll(last + milliseconds(250)),
            Outgoing::kAnnouncement);
}

// The PTR record of `_umbra._tcp.local.` that points at the instance, with
// half its TTL of 4500 s or more left (section 7.1).
Message QueryKnowing(std::uint32_t ttl) {
  Message query = Question(std::string(kServiceType), RecordType::kPtr);
  query.records.push_back({
      .section = Section::kAnswer,
      .name = std::string(kServiceType),
      .ttl = ttl,
      .data = PtrData{.target = std::string(kInstanceName)},
  });
  return query;
}

// A query that lists the coordinator's PTR record among its known answers,
// with at least half its TTL left, already knows it: answering would only
// load the link (known-answer suppression, section 7.1).
TEST(ResponderTest, DoesNotAnswerAQueryThatKnowsTheAnswer) {
  Announced announced = Announce(7);
  const Clock::time_point asked = LastSent(announced) + seconds(5);

  static_cast<void>(
      announced.responder.Receive(QueryKnowing(4500), kRivalAddress, asked));

  EXPECT_EQ(announced.responder.Deadline(), Clock::time_point::max());
  EXPECT_FALSE(announced.responder.Poll(asked + seconds(1)).has_value());
}

// A known answer with less than half its TTL left is about to expire from
// the asker's cache, so the coordinator answers to refresh it.
TEST(ResponderTest, AnswersAQueryWhoseKnownAnswerIsStale) {
  Announced announced = Announce(7);
  const Clock::time_point asked = LastSent(announced) + seconds(5);

  static_cast<void>(
      announced.responder.Receive(QueryKnowing(2000), kRivalAddress, asked));

  const Clock::time_point due = announced.responder.Deadline();
  EXPECT_LE(due, asked + milliseconds(120));
  EXPECT_EQ(announced.responder.Poll(due), Outgoing::kAnnouncement);
}

// The coordinator hears its own announcements looped back; records equal
// to its own are no conflict, and need no answer.
TEST(ResponderTest, IgnoresItsOwnAnnouncement) {
  Announced announced = Announce(7);
  const Clock::time_point heard = LastSent(announced) + milliseconds(1);

  EXPECT_FALSE(announced.responder
                   .Receive(Heard(ext::mdns::EncodeAnnouncement(OwnInstance())),
                            kOwnAddress, heard)
                   .has_value());

  EXPECT_EQ(announced.responder.Deadline(), Clock::time_point::max());
}

// A machine that announces the name after the coordinator has, with other
// records, is a conflict (section 9). The coordinator reports it once, for
// a warning, and announces again at once, as soon as the rate of answers to
// probes allows, so that the cache-flush bit of its records makes every
// cache drop the rival's; it does not answer every later announcement of
// the same rival, or two coordinators would announce at each other without
// end.
TEST(ResponderTest, DefendsAgainstARivalAnnouncementOnce) {
  Announced announced = Announce(7);
  const Clock::time_point heard = LastSent(announced) + seconds(5);
  const Message rival_announcement =
      Heard(ext::mdns::EncodeAnnouncement(RenderInstance("render-02", 5000)));

  const std::optional<Rival> rival =
      announced.responder.Receive(rival_announcement, kRivalAddress, heard);

  ASSERT_TRUE(rival.has_value());
  EXPECT_EQ(rival.value_or(Rival{}).host, "render-02");
  EXPECT_EQ(announced.responder.state(), ResponderState::kAnnounced);
  EXPECT_EQ(announced.responder.Poll(heard), Outgoing::kAnnouncement);

  EXPECT_FALSE(
      announced.responder
          .Receive(rival_announcement, kRivalAddress, heard + seconds(5))
          .has_value());
  EXPECT_EQ(announced.responder.Deadline(), Clock::time_point::max());
}

}  // namespace
}  // namespace umbra::discovery
