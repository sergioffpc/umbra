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
// 3. remote_protocol_fuzzer: each message of a run, as protocol.h encodes
//    it, behind its kind's number: the run, a join, a refusal, a frame, a
//    commit with a product's view, a request, a block, a film's readiness
//    and grant, its header and a chunk, a heartbeat, the figures of a
//    frame, and a leave with them and one without.
//
// Usage: umbra_fuzz_seeds DIR

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fuzz.h"
#include "handshake.h"
#include "replay_connection.h"
#include "umbra/cluster/frame.h"
#include "umbra/cluster/message.h"
#include "umbra/core/error.h"
#include "umbra/device/device.h"
#include "umbra/device/frame_parameters.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/ext/mdns/records.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"

namespace umbra::fuzz {
namespace {

using cluster::Greeting;
using cluster::kControlRole;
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
                   .role = kControlRole,
                   .session = 0,
                   .build = build}},
           Stream{"welcome-control",
                  MessageKind::kWelcome,
                  {.version = kVersion,
                   .role = kControlRole,
                   .session = 1,
                   .build = build}},
           Stream{"refusal",
                  MessageKind::kWelcome,
                  {.version = kVersion + 1,
                   .role = kControlRole,
                   .session = 0,
                   .build = build}},
           Stream{"refusal-build",
                  MessageKind::kWelcome,
                  {.version = kVersion,
                   .role = kControlRole,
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
         .role = kControlRole,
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
         .role = kControlRole,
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

// The payload of the last message `connection` recorded, which it recorded
// alone: what follows its frame's header.
std::span<const std::byte> LastPayload(const ReplayConnection& connection) {
  const std::span<const std::byte> sent = connection.sent();
  Require(sent.size() >= cluster::kFrameHeaderBytes, "a message is framed");
  return sent.subspan(cluster::kFrameHeaderBytes);
}

// Writes into `dir`, as `name`, a seed of remote_protocol_fuzzer: the
// number of `kind`, then `payload`.
void WriteMessageSeed(const std::filesystem::path& dir, std::string_view name,
                      MessageKind kind, std::span<const std::byte> payload) {
  std::vector<std::byte> seed{std::byte{static_cast<std::uint8_t>(kind)}};
  seed.insert(seed.end(), payload.begin(), payload.end());
  WriteSeed(dir, name, seed);
}

// Writes into `dir`, as `name`, the seed of `message`, of `kind`, as
// remote::Send encodes it.
template <typename T>
void WriteRemoteSeed(const std::filesystem::path& dir, std::string_view name,
                     MessageKind kind, const T& message) {
  ReplayConnection connection;
  Require(remote::Send(connection, message).has_value(), "a message is sent");
  WriteMessageSeed(dir, name, kind, LastPayload(connection));
}

// The figures of a frame of a render node of one device.
remote::RenderNodeFigures FiguresOfAFrame() {
  remote::RenderNodeFigures figures;
  figures.frame = 2;
  figures.devices.push_back({
      .name = "cpu0",
      .fit = render::CommitFit::kFits,
      .commit = {},
      .products = {{.passes = 4, .time = {}, .waiting = {}}},
      .waiting = {},
  });
  figures.scene_file_system = "ext4";
  return figures;
}

// Writes the messages of a run into `dir`.
void WriteRemoteSeeds(const std::filesystem::path& dir) {
  const remote::ProductFrame product{.frame = 2, .product = 1};
  WriteRemoteSeed(dir, "run", MessageKind::kRun,
                  remote::RunMessage{.scene = "/scenes/shot.usda",
                                     .settings = "",
                                     .time_codes = {1.0, std::nullopt},
                                     .current_frame = 1});
  WriteRemoteSeed(
      dir, "join", MessageKind::kJoin,
      remote::NodeJoin{
          .host = "render-01",
          .devices = {{.name = "cpu0",
                       .kind = device::DeviceKind::kCpu,
                       .memory_bytes = 1024}},
          .identity = {.layers = {{.identifier = "shot.usda", .sha1 = "ab"}},
                       .color_config = {.source = "builtin", .sha1 = "cd"}},
          .load_time = std::chrono::nanoseconds(5)});
  WriteRemoteSeed(dir, "refusal", MessageKind::kRefused,
                  remote::Refusal{.reason = "another stage"});
  WriteRemoteSeed(
      dir, "frame", MessageKind::kFrame,
      remote::FrameAnnouncement{
          .frame = 2, .time_code = 24.0, .products = {"beauty.exr"}});
  WriteRemoteSeed(
      dir, "committed", MessageKind::kCommitted,
      remote::CommittedFrame{
          .frame = 2,
          .devices = {{.fit = remote::DeviceFit::kFits, .held_bytes = 64},
                      {.fit = remote::DeviceFit::kSatOut, .held_bytes = 0}},
          .views = {{}}});
  WriteRemoteSeed(dir, "request", MessageKind::kBlockRequest,
                  remote::PassRequest{.frame = 2});
  WriteRemoteSeed(
      dir, "block", MessageKind::kBlock,
      remote::PassBlock{.product = product,
                        .passes = {.first = 4, .end = 8},
                        .film_interval = remote::kFirstFilmInterval});
  WriteRemoteSeed(dir, "film-ready", MessageKind::kFilmReady,
                  remote::FilmReady{.product = product});
  WriteRemoteSeed(dir, "film-grant", MessageKind::kFilmSend,
                  remote::FilmGrant{.product = product});
  WriteRemoteSeed(dir, "heartbeat", MessageKind::kHeartbeat,
                  remote::NodeHeartbeat{.frame = 2, .finished = {4, 0}});
  WriteRemoteSeed(dir, "figures", MessageKind::kFigures, FiguresOfAFrame());
  WriteRemoteSeed(
      dir, "leave", MessageKind::kLeave,
      remote::NodeLeave{
          .reason = "suspended", .message = "", .figures = FiguresOfAFrame()});
  WriteRemoteSeed(dir, "leave-failed", MessageKind::kLeave,
                  remote::NodeLeave{.reason = "a device failed",
                                    .message = "out of memory",
                                    .figures = std::nullopt});
  std::vector<float> means(8, 0.5F);
  const std::array planes = {device::FilmVar{
      .source = device::VarSource::kColor,
      .pixels = means,
      .channels = 4,
  }};
  remote::FilmSender film(
      product,
      device::PassRanges{{.first = 0, .end = 2}, {.first = 4, .end = 6}},
      planes);
  for (const auto& [name, kind] :
       {std::pair{"film-header", MessageKind::kFilmHeader},
        std::pair{"film-chunk", MessageKind::kFilmChunk}}) {
    ReplayConnection connection;
    Require(film.SendNext(connection).has_value(), "a film's message is sent");
    WriteMessageSeed(dir, name, kind, LastPayload(connection));
  }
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
  umbra::fuzz::WriteCorpus(root, "remote_protocol_fuzzer",
                           umbra::fuzz::WriteRemoteSeeds);
  return 0;
}
