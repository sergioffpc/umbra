// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the decoders of the messages a coordinator and a
// render node exchange once their greetings are done
// (include/umbra/remote/protocol.h). Its input is one message's payload
// from a peer nobody vouches for: in a cluster without a token any machine
// on the network may join as a render node, and a render node reads
// whatever answers at its coordinator's address. See fuzz/fuzz.h for
// fuzzing.
//
// The input's first byte is a MessageKind's number, which picks the decoder
// of that kind among every Read* of the protocol, and the rest is the
// payload it reads (fuzz/seeds.cc writes the seeds so). An input whose
// first byte is of no kind a decoder reads is skipped, and so is a payload
// longer than its kind's MaxPayload, since the framing refuses it before
// any decoder sees it (include/umbra/cluster/message.h). On any payload:
// - a decoder gives a message or fails with kInvalidArgument;
// - a message it gives, of a kind the protocol has an encoder for, makes a
//   round trip: encoded, it decodes again, and encodes into the same bytes.
//   The first encoding need not be the payload's bytes, since a decoder
//   merges the pass ranges a payload lists apart, so the check is that the
//   encoding is stable, not that it gives the input back;
// - a film chunk's bytes are whole floats, the payload's last bytes.
//
// 1. Pick the decoder of the first byte's kind, and decode the rest.
// 2. Check its answer, and the round trip of the message it gives.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include "fuzz.h"
#include "replay_connection.h"
#include "umbra/cluster/connection.h"
#include "umbra/cluster/frame.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/remote/protocol.h"

namespace umbra::fuzz {
namespace {

using cluster::MessageKind;
using core::ErrorCode;

// A decoder of the protocol: the payload of a message of its kind to the
// message, or an error.
template <typename T>
using Reader = std::expected<T, core::Error> (*)(std::span<const std::byte>);

// A message the protocol has an encoder for, remote::Send.
template <typename T>
concept Encodable =
    requires(cluster::Connection& connection, const T& message) {
      remote::Send(connection, message);
    };

// The payload remote::Send gives `message`, which must send.
template <Encodable T>
std::vector<std::byte> Encode(const T& message) {
  ReplayConnection connection;
  Require(remote::Send(connection, message).has_value(),
          "a decoded message can be sent again");
  const std::span<const std::byte> sent = connection.sent();
  Require(sent.size() >= cluster::kFrameHeaderBytes,
          "a message sent is framed");
  const std::span<const std::byte> payload =
      sent.subspan(cluster::kFrameHeaderBytes);
  return {payload.begin(), payload.end()};
}

// Checks `kRead`, the decoder of messages T, on `payload`, as the contract
// above says.
template <typename T, Reader<T> kRead>
void Check(std::span<const std::byte> payload) {
  const std::expected<T, core::Error> decoded = kRead(payload);
  if (!decoded.has_value()) {
    Require(decoded.error().code() == ErrorCode::kInvalidArgument,
            "a payload that does not decode fails with kInvalidArgument");
    return;
  }
  if constexpr (Encodable<T>) {
    const std::vector<std::byte> encoded = Encode(*decoded);
    const std::expected<T, core::Error> again = kRead(encoded);
    Require(again.has_value(), "a message encoded decodes");
    Require(Encode(*again) == encoded,
            "a message decoded from its encoding encodes the same");
  }
}

// Checks ReadFilmChunk on `payload`: a chunk is whole floats, the payload's
// last bytes.
void CheckChunk(std::span<const std::byte> payload) {
  const auto chunk = remote::ReadFilmChunk(payload);
  if (!chunk.has_value()) {
    Require(chunk.error().code() == ErrorCode::kInvalidArgument,
            "a payload that does not decode fails with kInvalidArgument");
    return;
  }
  Require(chunk->bytes.size() % sizeof(float) == 0,
          "a film chunk holds whole floats");
  Require(
      chunk->bytes.size() <= payload.size() &&
          std::ranges::equal(chunk->bytes, payload.last(chunk->bytes.size())),
      "a film chunk's bytes are its payload's last bytes");
}

// A decoder to fuzz: the kind of message it reads, and how to check it.
struct Decoder {
  MessageKind kind;
  void (*check)(std::span<const std::byte>);
};

// Every decoder of the protocol, in the order of protocol.h.
constexpr std::array kDecoders = {
    Decoder{MessageKind::kRun, Check<remote::RunMessage, remote::ReadRun>},
    Decoder{MessageKind::kJoin, Check<remote::NodeJoin, remote::ReadJoin>},
    Decoder{MessageKind::kRefused, Check<remote::Refusal, remote::ReadRefusal>},
    Decoder{MessageKind::kFrame,
            Check<remote::FrameAnnouncement, remote::ReadFrame>},
    Decoder{MessageKind::kCommitted,
            Check<remote::CommittedFrame, remote::ReadCommitted>},
    Decoder{MessageKind::kBlockRequest,
            Check<remote::PassRequest, remote::ReadPassRequest>},
    Decoder{MessageKind::kBlock, Check<remote::PassBlock, remote::ReadBlock>},
    Decoder{MessageKind::kFilmReady,
            Check<remote::FilmReady, remote::ReadFilmReady>},
    Decoder{MessageKind::kFilmSend,
            Check<remote::FilmGrant, remote::ReadFilmGrant>},
    Decoder{MessageKind::kLeave, Check<remote::NodeLeave, remote::ReadLeave>},
    Decoder{MessageKind::kHeartbeat,
            Check<remote::NodeHeartbeat, remote::ReadHeartbeat>},
    Decoder{MessageKind::kFigures,
            Check<remote::RenderNodeFigures, remote::ReadFigures>},
    Decoder{MessageKind::kFilmHeader,
            Check<remote::FilmHead, remote::ReadFilmHead>},
    Decoder{MessageKind::kFilmChunk, CheckChunk},
};

}  // namespace
}  // namespace umbra::fuzz

// The entry point libFuzzer calls with each input, `size` bytes at `data`.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::span<const std::byte> input = umbra::fuzz::InputBytes(data, size);
  if (input.empty()) {
    return 0;
  }
  const auto kind = std::to_integer<std::uint32_t>(input.front());
  const auto* const decoder = std::ranges::find_if(
      umbra::fuzz::kDecoders, [kind](const umbra::fuzz::Decoder& candidate) {
        return static_cast<std::uint32_t>(candidate.kind) == kind;
      });
  if (decoder == umbra::fuzz::kDecoders.end()) {
    return 0;
  }
  const std::span<const std::byte> payload = input.subspan(1);
  const auto limit = umbra::cluster::MaxPayload(decoder->kind);
  if (!limit.has_value() || payload.size() > *limit) {
    return 0;
  }
  decoder->check(payload);
  return 0;
}
