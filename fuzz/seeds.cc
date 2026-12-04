// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes the seed corpora of the fuzz targets (see fuzz/fuzz.h): the
// messages a peer really sends, each written by the encoder its parser
// answers, one file per message, into <dir>/<target>/. The fuzz-seeds
// target of fuzz/CMakeLists.txt runs it on fuzz/corpus/; run it
// again when an encoder changes.
//
// 1. mdns_records_fuzzer: the query for kServiceType, and the probe, the
//    announcement and the goodbye of an instance, with TXT strings and two
//    addresses, and of one with neither.
// 2. cluster_connection_fuzzer: what a connection carries from its first
//    byte, recorded through a connection in memory
//    (fuzz/replay_connection.h): each end's greetings, the render node's
//    followed by its answer to the token's challenge and the coordinator's
//    by its challenge and its verdict, accepted or refused, a refusal of
//    another protocol version and one of another build, and a control
//    connection's hello and answer followed by the first messages of a
//    run.
//
// Usage: umbra_fuzz_seeds DIR

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <vector>

#include "fuzz.h"
#include "handshake.h"
#include "replay_connection.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/ext/mdns/records.h"

namespace umbra::fuzz {
namespace {

using cluster::ConnectionRole;
using cluster::Greeting;
using cluster::MessageKind;

// Writes `bytes` to the file `name` of `dir`, which exists.
void WriteSeed(const std::filesystem::path& dir, std::string_view name,
               std::span<const std::byte> bytes) {
  std::ofstream file(dir / name, std::ios::binary | std::ios::trunc);
  // SAFETY: an ofstream writes chars; the view covers the same bytes.
  UMBRA_UNSAFE_BUFFER_BEGIN
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): an ofstream
  // takes the bytes as chars, which may alias any object.
  file.write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  UMBRA_UNSAFE_BUFFER_END
  Require(file.good(), "a seed is written whole");
}

// The value of `encoded`, which must have been encoded.
template <typename T>
const T& Encoded(const std::expected<T, core::Error>& encoded) {
  Require(encoded.has_value(), "a seed encodes");
  return *encoded;
}

// Writes the mDNS messages into `dir`.
void WriteMdnsSeeds(const std::filesystem::path& dir) {
  using ext::mdns::Instance;
  const Instance full{
      .name = "render-01",
      .host = "render-01",
      .port = 7300,
      .addresses = {{.octets = {10, 0, 0, 5}}, {.octets = {192, 168, 1, 7}}},
      .txt = {{.key = "version", .value = "2"}, {.key = "gpu", .value = ""}},
  };
  const Instance bare{
      .name = "worker",
      .host = "node",
      .port = 1,
      .addresses = {},
      .txt = {},
  };
  WriteSeed(dir, "query", Encoded(ext::mdns::EncodeQuery()));
  WriteSeed(dir, "probe", Encoded(ext::mdns::EncodeProbe(full)));
  WriteSeed(dir, "announcement", Encoded(ext::mdns::EncodeAnnouncement(full)));
  WriteSeed(dir, "goodbye", Encoded(ext::mdns::EncodeGoodbye(full)));
  WriteSeed(dir, "bare-probe", Encoded(ext::mdns::EncodeProbe(bare)));
  WriteSeed(dir, "bare-announcement",
            Encoded(ext::mdns::EncodeAnnouncement(bare)));
}

// Sends `greeting` as a message of `kind`, kHello or kWelcome, framed as
// the handshake frames it, on `connection`, which records it.
void Greet(ReplayConnection& connection, MessageKind kind,
           const Greeting& greeting) {
  Require(cluster::SendGreeting(connection, kind, greeting).has_value(),
          "a greeting is sent");
}

// Writes a message of `kind` with `payload` into `connection`.
void Send(ReplayConnection& connection, MessageKind kind,
          std::span<const std::byte> payload = {}) {
  Require(connection.Send(kind, payload).has_value(), "a message is sent");
}

// Writes into `dir` the stream `connection` recorded, as `name`.
void WriteStream(const std::filesystem::path& dir, std::string_view name,
                 const ReplayConnection& connection) {
  WriteSeed(dir, name, connection.sent());
}

// Writes the streams of a connection into `dir`.
void WriteClusterSeeds(const std::filesystem::path& dir) {
  constexpr std::uint32_t kVersion = cluster::kProtocolVersion;
  const cluster::Build build = RecordedBuild();
  const std::array<std::byte, 8> small{};
  struct Stream {
    std::string_view name;
    MessageKind kind;
    Greeting greeting;
  };
  // The token's messages, as two ends holding one send them; their bytes,
  // not their proofs, are what the parsers read.
  cluster::Nonce nonce{};
  nonce.fill(std::byte{0x5a});
  cluster::Proof proof{};
  proof.fill(std::byte{0xa5});
  const cluster::Challenge challenge{.token = cluster::TokenHeld::kYes,
                                     .nonce = nonce};
  const cluster::Answer answer{
      .token = cluster::TokenHeld::kYes, .nonce = nonce, .proof = proof};
  const auto sent = [](const std::expected<void, core::Error>& result) {
    Require(result.has_value(), "a message of the token is sent");
  };
  for (const Stream& stream : {
           Stream{"hello-control",
                  MessageKind::kHello,
                  {.version = kVersion,
                   .role = ConnectionRole::kControl,
                   .session = 0,
                   .build = build}},
           Stream{"welcome-control",
                  MessageKind::kWelcome,
                  {.version = kVersion,
                   .role = ConnectionRole::kControl,
                   .session = 1,
                   .build = build}},
           Stream{"refusal",
                  MessageKind::kWelcome,
                  {.version = kVersion + 1,
                   .role = ConnectionRole::kControl,
                   .session = 0,
                   .build = build}},
           Stream{"refusal-build",
                  MessageKind::kWelcome,
                  {.version = kVersion,
                   .role = ConnectionRole::kControl,
                   .session = 0,
                   .build = {.version = build.version, .commit = "another"}}},
       }) {
    ReplayConnection connection;
    Greet(connection, stream.kind, stream.greeting);
    if (stream.kind == MessageKind::kHello) {
      sent(cluster::SendAnswer(connection, answer));
    } else if (stream.greeting.session != 0) {
      sent(cluster::SendChallenge(connection, challenge));
      sent(cluster::SendVerdict(
          connection,
          {.verdict = cluster::Verdict::kAccepted, .proof = proof}));
    }
    WriteStream(dir, stream.name, connection);
  }
  ReplayConnection refused;
  Greet(refused, MessageKind::kWelcome,
        {.version = kVersion,
         .role = ConnectionRole::kControl,
         .session = 1,
         .build = build});
  sent(cluster::SendChallenge(
      refused, {.token = cluster::TokenHeld::kNo, .nonce = nonce}));
  sent(cluster::SendVerdict(refused,
                            {.verdict = cluster::Verdict::kTokenUnexpected}));
  WriteStream(dir, "refusal-token", refused);
  ReplayConnection run;
  Greet(run, MessageKind::kHello,
        {.version = kVersion,
         .role = ConnectionRole::kControl,
         .session = 0,
         .build = build});
  sent(cluster::SendAnswer(run, answer));
  Send(run, MessageKind::kJoin, small);
  Send(run, MessageKind::kHeartbeat);
  Send(run, MessageKind::kBlockRequest, small);
  Send(run, MessageKind::kCommitted, small);
  Send(run, MessageKind::kFilmHeader, small);
  Send(run, MessageKind::kLeave, small);
  Send(run, MessageKind::kEnd);
  WriteStream(dir, "control-run", run);
}

// Writes the corpus of `target` into `root`/`target` with `write`.
void WriteCorpus(const std::filesystem::path& root, std::string_view target,
                 void (*write)(const std::filesystem::path&)) {
  const std::filesystem::path dir = root / target;
  std::filesystem::create_directories(dir);
  write(dir);
}

}  // namespace
}  // namespace umbra::fuzz

// Writes the corpora into the directory of the first argument.
int main(int argc, char** argv) {
  // SAFETY: the C runtime passes argc arguments in argv.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<const char* const> args(argv, static_cast<std::size_t>(argc));
  UMBRA_UNSAFE_BUFFER_END
  if (args.size() != 2) {
    std::println(stderr, "usage: umbra_fuzz_seeds DIR");
    return 2;
  }
  const std::filesystem::path root = args.back();
  umbra::fuzz::WriteCorpus(root, "mdns_records_fuzzer",
                           umbra::fuzz::WriteMdnsSeeds);
  umbra::fuzz::WriteCorpus(root, "cluster_connection_fuzzer",
                           umbra::fuzz::WriteClusterSeeds);
  return 0;
}
