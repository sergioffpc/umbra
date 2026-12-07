// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a message crosses a connection between a coordinator and a render node:
// as a frame, a header of the payload's length and the message's kind followed
// by the payload (docs/adr/0022-remote-devices-are-reached-over-tcp.md).
//
// A TCP connection is a stream of bytes, not of messages (RFC 9293,
// section 2.2): one send may arrive in several reads, and several sends in
// one. The receiver finds where each message ends from its header:
//
//   offset  bytes  field
//   0       8      length of the payload, in bytes, unsigned
//   8       4      kind (include/umbra/cluster/message.h), unsigned
//   12      length payload
//
// Every integer of the protocol is little-endian, the byte order of every
// host umbra builds for, so neither end swaps bytes. The length is 64 bits
// because a change set or a film may exceed 4 GiB. The header never
// changes from one build to the next, so that two builds can always read
// each other's greeting and refuse each other with both builds named
// (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
//
// A FrameReader rebuilds the messages from the stream, a piece at a time:
// it says where the next bytes go, the rest of the header or of the
// payload, checks the header as soon as it is whole, and holds the payload
// in a buffer it reuses from one message to the next, so a connection
// allocates only when a message is larger than any before it. It
// allocates as the payload arrives, a buffer of at most 64 KiB or twice
// what has arrived, so that a peer whose header claims a payload of a
// terabyte, and sends none of it, costs no more than its bytes do.
//
// Sources: W. Eddy (ed.), "Transmission Control Protocol (TCP)", RFC 9293,
// IETF, 2022, https://www.rfc-editor.org/rfc/rfc9293, section 2.2.

#ifndef UMBRA_CLUSTER_FRAME_H_
#define UMBRA_CLUSTER_FRAME_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::cluster {

// The bytes of a frame's header: the 8 of the length and the 4 of the kind.
inline constexpr std::size_t kFrameHeaderBytes = 12;

// A frame's header as it crosses the connection.
using FrameHeader = std::array<std::byte, kFrameHeaderBytes>;

// The header of a message of `kind` whose payload is `length` bytes.
[[nodiscard]] FrameHeader EncodeFrameHeader(MessageKind kind,
                                            std::uint64_t length);

// Rebuilds messages from the bytes of a connection, in the order they
// arrive. One thread at a time uses it: the connection's receiver.
class FrameReader {
 public:
  // Where the next bytes of the stream go: the part of the header still
  // missing, or of the payload, as much of it as the buffer holds; the
  // buffer grows when the payload's bytes have filled it. Empty once the
  // message is complete. The span lives until the next Space, Advance or
  // Next.
  [[nodiscard]] std::span<std::byte> Space() UMBRA_LIFETIMEBOUND;
  // Takes the first `count` bytes of Space(), which the caller has filled.
  // When they complete the header, it checks it: a kind that is not one, or
  // a length beyond the kind's MaxPayload, fails with kOutOfRange, and the
  // stream cannot be read further. `count` is at most Space().size().
  [[nodiscard]] std::expected<void, core::Error> Advance(std::size_t count);
  // Starts the next message, keeping the payload's buffer.
  void Next();

  // Whether the message's header and its whole payload have arrived.
  [[nodiscard]] bool IsComplete() const;
  // Whether any byte of the message has arrived: a stream that ends now
  // ends in the middle of it.
  [[nodiscard]] bool HasBegun() const;
  // The kind of the message; valid once IsComplete().
  [[nodiscard]] MessageKind kind() const { return kind_; }
  // The payload of the message; valid once IsComplete(), until Next.
  [[nodiscard]] std::span<const std::byte> payload() const UMBRA_LIFETIMEBOUND {
    return payload_;
  }

 private:
  // The header as it arrives, its first header_filled_ bytes valid.
  FrameHeader header_{};
  // How many bytes of header_ have arrived, up to kFrameHeaderBytes.
  std::size_t header_filled_ = 0;
  // The kind the header names, once it is whole.
  MessageKind kind_ = MessageKind::kNone;
  // The length of the payload the header gives, once it is whole, at most
  // the kind's MaxPayload.
  std::uint64_t length_ = 0;
  // The payload as it arrives, sized ahead of it as Space grows it, and to
  // length_ once it is whole; its capacity stays from one message to the
  // next.
  std::vector<std::byte> payload_;
  // How many bytes of payload_ have arrived.
  std::size_t payload_filled_ = 0;
};

}  // namespace umbra::cluster

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_CLUSTER_FRAME_H_
