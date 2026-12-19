// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a message crosses a connection between a coordinator node and a render
// node. Each message crosses as a frame: a header, then the payload. The
// header holds the payload's length and the message's kind
// (docs/adr/0022-remote-devices-are-reached-over-tcp.md).
//
// A TCP connection is a stream of bytes, not of messages (RFC 9293,
// section 2.2). One send may arrive in several reads, and several sends in
// one read. So the receiver finds where each message ends from its header:
//
//   offset  bytes  field
//   0       8      length of the payload, in bytes, unsigned
//   8       4      kind (include/umbra/network/transport/message.h), unsigned
//   12      length payload
//
// Every integer of the protocol is little-endian. That is the byte order of
// every machine umbra builds for, so neither end swaps bytes. The length is
// 64 bits wide. The header is the same in every build. So two builds can
// always read each other's greeting, and refuse each other with both
// builds named (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
//
// A FrameReader rebuilds the messages from the stream, a piece at a time.
// It says where the next bytes go: into the rest of the header, or of the
// payload. It checks the header as soon as the header is whole.
//
// The FrameReader holds the payload in a buffer that it reuses from one
// message to the next. So a connection allocates only for a message larger
// than any before it. The buffer grows as the payload arrives. Each growth
// is to the larger of 64 KiB and twice what has arrived, and never beyond
// the payload's length. Say a peer's header claims a payload of a
// terabyte, and sends none of it. That peer costs no more memory than the
// bytes it sends.
//
// Sources: W. Eddy (ed.), "Transmission Control Protocol (TCP)", RFC 9293,
// IETF, 2022, https://www.rfc-editor.org/rfc/rfc9293, section 2.2.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/network/transport/message.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::network::transport {

// The bytes of a frame's header: 8 of the length and 4 of the kind.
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
  // Where the next bytes of the stream go. The span is the part of the
  // header still missing, or else as much of the payload as the buffer
  // holds. The buffer grows when the payload's bytes have filled it. The
  // span is empty once the message is complete. It lives until the next
  // Space, Advance or Next.
  [[nodiscard]] std::span<std::byte> Space() UMBRA_LIFETIMEBOUND;
  // Takes the first `count` bytes of Space(), which the caller has filled.
  // `count` is at most Space().size(). When the bytes complete the header,
  // Advance checks it. Fails with kOutOfRange for a value that is not a
  // kind, or a length beyond the kind's MaxPayload. The stream cannot be
  // read further after that.
  [[nodiscard]] std::expected<void, base::core::Error> Advance(
      std::size_t count);
  // Starts the next message, keeping the payload's buffer.
  void Next();

  // Whether the message's header and its whole payload have arrived.
  [[nodiscard]] bool IsComplete() const;
  // Whether any byte of the message has arrived. If so, a stream that ends
  // now ends in the middle of the message.
  [[nodiscard]] bool HasBegun() const;
  // The kind of the message. Valid once IsComplete().
  [[nodiscard]] MessageKind kind() const { return kind_; }
  // The payload of the message. Valid from IsComplete() until Next.
  [[nodiscard]] std::span<const std::byte> payload() const UMBRA_LIFETIMEBOUND {
    return payload_;
  }

 private:
  // The header as it arrives. Its first header_filled_ bytes are valid.
  FrameHeader header_{};
  // How many bytes of header_ have arrived, up to kFrameHeaderBytes.
  std::size_t header_filled_ = 0;
  // The kind the header names, once it is whole.
  MessageKind kind_ = MessageKind::kNone;
  // The length of the payload that the header gives, once the header is
  // whole. It is at most the kind's MaxPayload.
  std::uint64_t length_ = 0;
  // The payload as it arrives. Space sizes it ahead of the bytes, and to
  // length_ at the end. Its capacity stays from one message to the next.
  std::vector<std::byte> payload_;
  // How many bytes of payload_ have arrived.
  std::size_t payload_filled_ = 0;
};

}  // namespace umbra::network::transport

UMBRA_ASSUME_NONNULL_END
