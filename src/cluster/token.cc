// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a cluster token is read from its text and kept: the text is checked
// character by character, so that an error names what is wrong without
// echoing the secret, and its bytes are wiped (ext::sodium::Wipe) before
// the memory that held them is freed or reused. The challenge-response it
// keys is in include/umbra/cluster/token.h.

#include "umbra/cluster/token.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/ext/sodium/sodium.h"

namespace umbra::cluster {
namespace {

using core::Error;
using core::ErrorCode;

// Whether `character` may be in a token: printable ASCII, from '!' to '~',
// neither a space nor a control character.
bool IsTokenCharacter(char character) {
  return character > ' ' && character <= '~';
}

// The kInvalidArgument error of a token that is `what`.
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
    ext::sodium::Wipe(bytes_);
    bytes_ = other.bytes_;
  }
  return *this;
}

ClusterToken& ClusterToken::operator=(ClusterToken&& other) noexcept {
  if (this != &other) {
    ext::sodium::Wipe(bytes_);
    bytes_ = std::move(other.bytes_);
  }
  return *this;
}

ClusterToken::~ClusterToken() { ext::sodium::Wipe(bytes_); }

}  // namespace umbra::cluster
