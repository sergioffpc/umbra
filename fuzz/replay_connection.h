// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A connection in memory whose peer is a recorded stream of bytes. It
// receives the stream, cut into pieces. It keeps what it sends.
//
// Two users. The fuzz target of the cluster's connections reads the input of
// each run through it, as the bytes a peer sent. The seeds record through it
// the bytes that the encoders send.
//
// The connection is a transport of its own. It moves the bytes, and
// Connection frames them (include/umbra/network/transport/connection.h).
//
// The pieces. TCP may cut a stream anywhere (RFC 9293, section 2.2). So the
// pieces vary in size, cycling from 1 to 16 bytes. The header of a frame
// then arrives in several pieces as well as in one.

#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <expected>
#include <span>
#include <vector>

#include "fuzz.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/frame.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::fuzz {

// The build of umbra of every recorded stream. The seeds' greetings carry
// it, and the fuzz target reads them as an end of that build. It is fixed,
// not base::core::ThisBuild. So the corpus does not change with each
// commit, and its greetings get past the check of the build to what follows.
[[nodiscard]] inline base::core::Build RecordedBuild() {
  return {.version = "0.0.0", .commit = "recorded"};
}

// One end of a connection, whose peer sent `stream`. Used from one thread.
class ReplayConnection final : public network::transport::Connection {
 public:
  // The end whose peer sent `stream`, which outlives the end. `stream` is
  // empty for an end that only sends.
  explicit ReplayConnection(
      std::span<const std::byte> stream UMBRA_LIFETIME_CAPTURE_BY_THIS = {})
      : rest_(stream) {}
  ReplayConnection(const ReplayConnection&) = delete;
  ReplayConnection& operator=(const ReplayConnection&) = delete;
  ReplayConnection(ReplayConnection&&) = delete;
  ReplayConnection& operator=(ReplayConnection&&) = delete;
  ~ReplayConnection() override = default;

  // How many bytes of the stream Receive has read so far. Connection never
  // reads past the message that it rebuilds. So after a message, this count
  // is where the message ends in the stream.
  [[nodiscard]] std::size_t consumed() const { return consumed_; }
  // Every byte sent so far, frames' headers included.
  [[nodiscard]] std::span<const std::byte> sent() const UMBRA_LIFETIMEBOUND {
    return sent_;
  }
  // The payload of the only message sent so far. It is what follows the
  // frame's header.
  [[nodiscard]] std::span<const std::byte> SentPayload() const
      UMBRA_LIFETIMEBOUND {
    Require(sent_.size() >= network::transport::kFrameHeaderBytes,
            "a message is framed");
    return std::span(sent_).subspan(network::transport::kFrameHeaderBytes);
  }

 private:
  // The most bytes one ReadSome hands out.
  static constexpr std::size_t kLargestPiece = 16;

  // See Connection: keeps every byte, unless the connection is shut.
  std::expected<std::size_t, base::core::Error> WriteSome(
      std::span<const std::byte> bytes, Flush /*flush*/) override {
    if (shut_) {
      return std::unexpected(base::core::Error(
          base::core::ErrorCode::kUnavailable, "the stream is shut"));
    }
    sent_.insert(sent_.end(), bytes.begin(), bytes.end());
    return bytes.size();
  }

  // See Connection. Gives the next piece of the stream, and the stream's end
  // once it is all read or shut. It never waits.
  std::expected<Chunk, base::core::Error> ReadSome(
      std::span<std::byte> into, std::chrono::nanoseconds /*wait*/) override {
    if (shut_ || rest_.empty()) {
      return Chunk{.stream = Stream::kEnded, .bytes = base::quantity::Bytes(0)};
    }
    const std::size_t piece = (pieces_ % kLargestPiece) + 1;
    ++pieces_;
    const std::size_t count = std::min({piece, into.size(), rest_.size()});
    std::ranges::copy(rest_.first(count), into.begin());
    rest_ = rest_.subspan(count);
    consumed_ += count;
    return Chunk{.stream = Stream::kBytes,
                 .bytes = base::quantity::Bytes(count)};
  }

  // See Connection.
  void Shut() override { shut_ = true; }

  // The bytes of the stream not read yet.
  std::span<const std::byte> rest_;
  // See consumed().
  std::size_t consumed_ = 0;
  // How many pieces ReadSome has handed out. The next piece's size follows
  // from it.
  std::size_t pieces_ = 0;
  // See sent().
  std::vector<std::byte> sent_;
  // Whether Close has shut the stream.
  bool shut_ = false;
};

}  // namespace umbra::fuzz

UMBRA_ASSUME_NONNULL_END
