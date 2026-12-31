// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a cluster token is read from its text, and wiped after its use.
// include/umbra/network/transport/token.h explains what the token is for.
//
// The reader checks the length of the text, and then each character. An error
// says what is wrong and at which position, and never shows the token, since
// errors reach the terminal and the logs. Before the memory of a token is freed
// or used again, its bytes are overwritten (base::bridge::sodium::Wipe). Freed
// memory would otherwise keep the secret.

#include "umbra/network/transport/token.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/bridge/sodium/sodium.h"
#include "umbra/base/core/error.h"

namespace umbra::network::transport {
namespace {

using base::core::Error;
using base::core::ErrorCode;

// Whether `character` may be in a token: printable ASCII from '!' to '~'.
// A space and a control character are refused.
bool IsTokenCharacter(char character) {
  return character > ' ' && character <= '~';
}

// The kInvalidArgument error of a token, whose message ends with `what`.
Error Invalid(std::string_view what) {
  return {ErrorCode::kInvalidArgument,
          std::format("the cluster token {}", what)};
}

}  // namespace

std::expected<ClusterToken, Error> ClusterToken::FromText(
    std::string_view text) {
  if (text.ends_with("\r\n")) {
    text.remove_suffix(2);
  } else if (text.ends_with('\n')) {
    text.remove_suffix(1);
  }
  if (text.size() < kMinTokenBytes) {
    return std::unexpected(
        Invalid(std::format("has {} characters; it needs at least {}",
                            text.size(), kMinTokenBytes)));
  }
  if (text.size() > kMaxTokenBytes) {
    return std::unexpected(
        Invalid(std::format("has {} characters; it may have {} at most",
                            text.size(), kMaxTokenBytes)));
  }
  const auto bad = static_cast<std::size_t>(std::ranges::distance(
      text.begin(), std::ranges::find_if_not(text, IsTokenCharacter)));
  if (bad != text.size()) {
    return std::unexpected(Invalid(std::format(
        "has whitespace or a character that is not printable ASCII at "
        "position {}",
        bad + 1)));
  }
  std::vector<std::byte> bytes(text.size());
  std::ranges::transform(text, bytes.begin(), [](char character) {
    return static_cast<std::byte>(character);
  });
  return ClusterToken(std::move(bytes));
}

ClusterToken& ClusterToken::operator=(const ClusterToken& other) {
  if (this != &other) {
    base::bridge::sodium::Wipe(bytes_);
    bytes_ = other.bytes_;
  }
  return *this;
}

ClusterToken& ClusterToken::operator=(ClusterToken&& other) noexcept {
  if (this != &other) {
    base::bridge::sodium::Wipe(bytes_);
    bytes_ = std::move(other.bytes_);
  }
  return *this;
}

ClusterToken::~ClusterToken() { base::bridge::sodium::Wipe(bytes_); }

}  // namespace umbra::network::transport
