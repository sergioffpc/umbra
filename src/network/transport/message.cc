// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The largest payload and the name of each kind of message. Each table is
// one switch with no default. Then -Wswitch names any kind a table misses.
// A value that is not a kind falls through both switches.

#include "umbra/network/transport/message.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace umbra::network::transport {

std::optional<std::uint64_t> MaxPayload(MessageKind kind) {
  switch (kind) {
    case MessageKind::kNone:
      return std::nullopt;
    case MessageKind::kHello:
    case MessageKind::kWelcome:
      return kMaxGreetingBytes;
    case MessageKind::kChallenge:
      return kChallengeBytes;
    case MessageKind::kAnswer:
      return kAnswerBytes;
    case MessageKind::kVerdict:
      return kVerdictBytes;
    case MessageKind::kEnd:
    case MessageKind::kAccepted:
    case MessageKind::kStop:
      return 0;
    case MessageKind::kReady:
    case MessageKind::kHeartbeat:
    case MessageKind::kCommitted:
    case MessageKind::kBlockRequest:
    case MessageKind::kBlock:
    case MessageKind::kBye:
    case MessageKind::kRun:
    case MessageKind::kRefused:
    case MessageKind::kFrame:
    case MessageKind::kFilmHeader:
    case MessageKind::kFilmChunk:
    case MessageKind::kFilmReady:
    case MessageKind::kFilmSend:
    case MessageKind::kFigures:
    case MessageKind::kPassesLost:
    case MessageKind::kLearn:
    case MessageKind::kSamples:
    case MessageKind::kField:
    case MessageKind::kSmallImage:
      return kSmallPayloadBytes;
  }
  return std::nullopt;
}

// NOLINTNEXTLINE(readability-function-size): a case per kind, for -Wswitch.
std::string_view MessageKindName(MessageKind kind) {
  switch (kind) {
    case MessageKind::kNone:
      return "none";
    case MessageKind::kHello:
      return "hello";
    case MessageKind::kWelcome:
      return "welcome";
    case MessageKind::kReady:
      return "join";
    case MessageKind::kHeartbeat:
      return "heartbeat";
    case MessageKind::kCommitted:
      return "committed";
    case MessageKind::kBlockRequest:
      return "block request";
    case MessageKind::kBlock:
      return "block";
    case MessageKind::kEnd:
      return "end";
    case MessageKind::kBye:
      return "leave";
    case MessageKind::kRun:
      return "run";
    case MessageKind::kAccepted:
      return "accepted";
    case MessageKind::kRefused:
      return "refused";
    case MessageKind::kFrame:
      return "frame";
    case MessageKind::kFilmHeader:
      return "film header";
    case MessageKind::kFilmChunk:
      return "film chunk";
    case MessageKind::kFilmReady:
      return "film ready";
    case MessageKind::kFilmSend:
      return "film send";
    case MessageKind::kStop:
      return "stop";
    case MessageKind::kFigures:
      return "figures";
    case MessageKind::kChallenge:
      return "challenge";
    case MessageKind::kAnswer:
      return "answer";
    case MessageKind::kVerdict:
      return "verdict";
    case MessageKind::kPassesLost:
      return "passes lost";
    case MessageKind::kLearn:
      return "learn";
    case MessageKind::kField:
      return "field";
    case MessageKind::kSamples:
      return "samples";
    case MessageKind::kSmallImage:
      return "small image";
  }
  return "unknown";
}

}  // namespace umbra::network::transport
