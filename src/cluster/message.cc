// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The largest payload and the name of each kind of message: one switch per
// table, with no default, so that -Wswitch names a kind a table misses. A
// value that is not a kind falls through both switches.

#include "umbra/cluster/message.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace umbra::cluster {

std::optional<std::uint64_t> MaxPayload(MessageKind kind) {
  switch (kind) {
    case MessageKind::kNone:
      return std::nullopt;
    case MessageKind::kHello:
    case MessageKind::kWelcome:
      return kMaxGreetingBytes;
    case MessageKind::kEnd:
    case MessageKind::kAccepted:
    case MessageKind::kStop:
      return 0;
    case MessageKind::kJoin:
    case MessageKind::kHeartbeat:
    case MessageKind::kCommitted:
    case MessageKind::kProduct:
    case MessageKind::kBlockRequest:
    case MessageKind::kBlock:
    case MessageKind::kFailure:
    case MessageKind::kLeave:
    case MessageKind::kFilmRequest:
    case MessageKind::kRun:
    case MessageKind::kRefused:
    case MessageKind::kFrame:
    case MessageKind::kFilmHeader:
    case MessageKind::kFilmChunk:
    case MessageKind::kFilmReady:
    case MessageKind::kFilmSend:
    case MessageKind::kFigures:
      return kSmallPayloadBytes;
    case MessageKind::kChangeSet:
    case MessageKind::kFilm:
    case MessageKind::kFilmCopy:
      return kTransferPayloadBytes;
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
    case MessageKind::kJoin:
      return "join";
    case MessageKind::kHeartbeat:
      return "heartbeat";
    case MessageKind::kChangeSet:
      return "change set";
    case MessageKind::kCommitted:
      return "committed";
    case MessageKind::kProduct:
      return "product";
    case MessageKind::kBlockRequest:
      return "block request";
    case MessageKind::kBlock:
      return "block";
    case MessageKind::kFilm:
      return "film";
    case MessageKind::kFailure:
      return "failure";
    case MessageKind::kEnd:
      return "end";
    case MessageKind::kLeave:
      return "leave";
    case MessageKind::kFilmRequest:
      return "film request";
    case MessageKind::kFilmCopy:
      return "film copy";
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
  }
  return "unknown";
}

}  // namespace umbra::cluster
