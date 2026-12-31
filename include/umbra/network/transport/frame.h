// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a message crosses a connection: inside a frame, which says how long the
// message is and what it is. This file owns message framing, and the order of
// the bytes of every number that crosses.
//
// The problem. A coordinator node and a render node speak in messages, such as
// "here are passes to render". But a TCP connection carries a stream of bytes
// (include/umbra/network/transport/transport.h). It keeps the bytes in order,
// and does not remember where one write ended and the next began (RFC 9293,
// section 2.2). One message may arrive in several pieces, and one piece may
// hold the end of a message and the start of the next.
//
// The solution. A header of 12 bytes goes before each message. The rest of the
// message is its payload. The two together are a frame:
//
//   offset  bytes   field
//   0       8       the length of the payload, in bytes
//   8       4       the kind of the message
//   12      length  the payload
//
// The kind is a number that says what the message is
// (include/umbra/network/transport/message.h). The receiver reads 12 bytes, and
// then knows how many more belong to this message. The byte after them starts
// the next header.
//
// An example. A coordinator node sends a welcome of 26 bytes, and then a
// challenge of 36. With their headers they take 38 and 48 bytes. The network
// may deliver those 86 bytes in three pieces, of 20, 40 and 26 bytes:
//
//   sent       12     26       12      36
//           ├─────┼────────────┼─────┼─────────────────┤
//   byte    0     12           38    50                86
//           ├─────────┼───────────────────┼────────────┤
//   arrive       20            40               26
//
// The first piece holds the header of the welcome and 8 bytes of its payload.
// The second holds the other 18, the header of the challenge, and the first 10
// bytes of its payload. The third holds the last 26.
//
// The order of a number's bytes. A number of 8 bytes can be written with its
// lowest byte first or its highest byte first, and both ends must agree. Every
// number that umbra sends has its lowest byte first, which is called
// little-endian. The header of that welcome, a payload of 26 bytes and the kind
// 2, is
//
//   1a 00 00 00 00 00 00 00  02 00 00 00
//
// The machines that umbra runs on keep numbers in memory in this order too. So
// neither end rearranges any bytes.
//
// The header is the same in every build of umbra. So two different builds can
// read each other's first message, and refuse each other with an error that
// names both (docs/adr/0057-the-protocol-has-no-version-of-its-own.md).
//
// Reading the frames. A FrameReader puts the messages together again, one at a
// time. It says where the next bytes go: into the rest of the header, or into
// the payload. It never asks for a byte beyond the message that it reads. As
// soon as the header is whole, it checks that the kind exists and that the
// length is within the kind's limit.
//
// Memory. The reader keeps the payload in a buffer, and uses the same one for
// message after message. So it allocates only for a message larger than all
// those before it. The buffer also grows only as bytes arrive: first to 64 KiB,
// then to twice its size whenever it is full, and never beyond the payload's
// length. Suppose that a peer claims a payload of 1 MiB, and sends none of it.
// That costs the receiver 64 KiB, and not the 1 MiB.
//
// Source: W. Eddy (ed.), "Transmission Control Protocol (TCP)", RFC 9293, IETF,
// 2022, https://www.rfc-editor.org/rfc/rfc9293; section 2.2, the byte stream.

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
