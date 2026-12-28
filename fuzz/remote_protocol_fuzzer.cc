// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The fuzz target of the decoders of the messages that a coordinator node and a
// render node exchange once their greetings are done
// (include/umbra/network/protocol/protocol.h). The input is one message's
// payload, from a peer that nobody vouches for. In a cluster without a token,
// any machine on the network may join as a render node. A render node reads
// whatever answers at its coordinator node's address. See fuzz/fuzz.h for
// fuzzing.
//
// The input. Its first byte is a MessageKind's number. That number picks the
// decoder of its kind, among every Read* of the protocol. The rest of the
// input is the payload that the decoder reads. fuzz/seeds.cc writes the
// seeds this way. The target skips two kinds of input:
//
// - an input whose first byte is of no kind that a decoder reads;
// - a payload longer than its kind's MaxPayload. The framing refuses such a
//   payload before any decoder sees it
//   (include/umbra/network/transport/message.h).
//
// The contract, on any payload:
//
// - A decoder gives a message or fails with kInvalidArgument.
// - A message of a kind that the protocol has an encoder for makes a round
//   trip. Encoded, it decodes again, and encodes into the same bytes.
// - The first encoding need not equal the payload's bytes. A decoder merges
//   the pass ranges that a payload lists apart. So the check is that the
//   encoding is stable, not that it gives the input back.
// - A film chunk's bytes are whole floats, the payload's last bytes.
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
#include "umbra/base/core/error.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::fuzz {
namespace {

using base::core::ErrorCode;
using network::transport::MessageKind;

// A decoder of the protocol. It takes the payload of a message of its kind
// to the message, or to an error.
template <typename T>
using Reader =
    std::expected<T, base::core::Error> (*)(std::span<const std::byte>);

// A message that the protocol has an encoder for, network::protocol::Send.
template <typename T>
concept Encodable =
    requires(network::transport::Connection& connection, const T& message) {
      network::protocol::Send(connection, message);
    };

// The payload that network::protocol::Send gives `message`. The send must
// succeed.
template <Encodable T>
std::vector<std::byte> Encode(const T& message) {
  ReplayConnection connection;
  Require(network::protocol::Send(connection, message).has_value(),
          "a decoded message can be sent again");
  const std::span<const std::byte> payload = connection.SentPayload();
  return {payload.begin(), payload.end()};
}

// Checks `kRead`, the decoder of messages T, on `payload`. The contract
// above says what holds.
template <typename T, Reader<T> kRead>
void Check(std::span<const std::byte> payload) {
  const std::expected<T, base::core::Error> decoded = kRead(payload);
  if (!decoded.has_value()) {
    Require(decoded.error().code() == ErrorCode::kInvalidArgument,
            "a payload that does not decode fails with kInvalidArgument");
    return;
  }
  if constexpr (Encodable<T>) {
    const std::vector<std::byte> encoded = Encode(*decoded);
    const std::expected<T, base::core::Error> again = kRead(encoded);
    Require(again.has_value(), "a message encoded decodes");
    Require(Encode(*again) == encoded,
            "a message decoded from its encoding encodes the same");
  }
}

// Checks ReadFilmChunk on `payload`. A chunk is whole floats, the payload's
// last bytes.
void CheckChunk(std::span<const std::byte> payload) {
  const auto chunk = network::protocol::ReadFilmChunk(payload);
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

// A decoder to fuzz: the kind of message that it reads, and how to check it.
struct Decoder {
  MessageKind kind;
  void (*check)(std::span<const std::byte>);
};

// Every decoder of the protocol, in the order of protocol.h.
constexpr std::array kDecoders = {
    Decoder{MessageKind::kRun,
            Check<network::protocol::RunMessage, network::protocol::ReadRun>},
    Decoder{MessageKind::kReady,
            Check<network::protocol::NodeReady, network::protocol::ReadReady>},
    Decoder{MessageKind::kRefused,
            Check<network::protocol::Refusal, network::protocol::ReadRefusal>},
    Decoder{MessageKind::kFrame, Check<network::protocol::FrameAnnouncement,
                                       network::protocol::ReadFrame>},
    Decoder{MessageKind::kCommitted, Check<network::protocol::CommittedFrame,
                                           network::protocol::ReadCommitted>},
    Decoder{MessageKind::kBlockRequest,
            Check<network::protocol::PassRequest,
                  network::protocol::ReadPassRequest>},
    Decoder{MessageKind::kBlock,
            Check<network::protocol::PassBlock, network::protocol::ReadBlock>},
    Decoder{
        MessageKind::kFilmReady,
        Check<network::protocol::FilmReady, network::protocol::ReadFilmReady>},
    Decoder{
        MessageKind::kFilmSend,
        Check<network::protocol::FilmGrant, network::protocol::ReadFilmGrant>},
    Decoder{MessageKind::kPassesLost, Check<network::protocol::PassesLost,
                                            network::protocol::ReadPassesLost>},
    Decoder{MessageKind::kBye,
            Check<network::protocol::NodeBye, network::protocol::ReadBye>},
    Decoder{MessageKind::kHeartbeat, Check<network::protocol::NodeHeartbeat,
                                           network::protocol::ReadHeartbeat>},
    Decoder{MessageKind::kFigures, Check<network::protocol::RenderNodeFigures,
                                         network::protocol::ReadFigures>},
    Decoder{
        MessageKind::kFilmHeader,
        Check<network::protocol::FilmHead, network::protocol::ReadFilmHead>},
    Decoder{MessageKind::kFilmChunk, CheckChunk},
    Decoder{MessageKind::kLearn,
            Check<network::protocol::LearnRound, network::protocol::ReadLearn>},
    Decoder{MessageKind::kField,
            Check<network::protocol::FieldChunk, network::protocol::ReadField>},
    Decoder{
        MessageKind::kSamples,
        Check<network::protocol::SampleChunk, network::protocol::ReadSamples>},
    Decoder{MessageKind::kSmallImage, Check<network::protocol::SmallImageChunk,
                                            network::protocol::ReadSmallImage>},
};

}  // namespace
}  // namespace umbra::fuzz

// The entry point that libFuzzer calls with each input, `size` bytes at
// `data`.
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
  const auto limit = umbra::network::transport::MaxPayload(decoder->kind);
  if (!limit.has_value() || payload.size() > *limit) {
    return 0;
  }
  decoder->check(payload);
  return 0;
}
