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
      return kGreetingBytes;
  }
  return std::nullopt;
}

std::string_view MessageKindName(MessageKind kind) {
  switch (kind) {
    case MessageKind::kNone:
      return "none";
    case MessageKind::kHello:
      return "hello";
    case MessageKind::kWelcome:
      return "welcome";
  }
  return "unknown";
}

}  // namespace umbra::cluster
