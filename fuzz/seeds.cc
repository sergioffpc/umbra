// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Writes the seed corpora of the fuzz targets (see fuzz/fuzz.h). Each input
// is one file, in <dir>/<target>/. The seeds are of two kinds:
//
// - The messages that a peer really sends, and the checkpoints that a run
//   writes. The encoder that each parser answers writes them.
// - IES files: those of the tests of ies (tests/render/frontend/ies/), and one
//   of each symmetry. They are written out here, since umbra writes none.
//
// The fuzz-seeds target of fuzz/CMakeLists.txt runs this program on
// fuzz/corpus/. Run it again when an encoder changes.
//
// Each target's seeds:
//
// 1. mdns_records_fuzzer:
//    - the query for kServiceType;
//    - the probe, the announcement and the goodbye of an instance with TXT
//      strings and two addresses;
//    - the probe and the announcement of an instance with neither.
// 2. cluster_connection_fuzzer: what a connection carries from its first
//    byte. A connection in memory records it (fuzz/replay_connection.h). The
//    seeds hold each end's greetings:
//    - the render node's greeting, which names its host, followed by its
//      answer to the token's challenge;
//    - the same greeting without a host, as a build released before the
//      host sends it;
//    - the coordinator node's greeting, followed by its challenge and its
//      verdict, accepted or refused;
//    - a refusal of another build;
//    - a control connection's hello and answer, followed by the first
//      messages of a run.
// 3. remote_protocol_fuzzer: each message of a run, as protocol.h encodes
//    it, behind the number of its kind:
//    - the run, a kReady, a refusal and a frame;
//    - a commit with a product's view, a request and a zone;
//    - a film's readiness and grant, its header and a chunk;
//    - a heartbeat with its sampled waits, one without them, and one of a
//      render node not ready yet, with its sampled waits alone;
//    - the figures of a frame under a CPU limit;
//    - the figures of a frame;
//    - a kBye of a render node that was asked to leave, with those figures,
//      and a kBye of one with a problem, without them;
//    - a round to learn for a display, a field for the next round and an
//      empty field for the render, a round's last chunk of light samples,
//      one of them from infinitely far, and a chunk of a small image.
// 4. ies_profile_fuzzer: an IES profile of each photometric type that umbra
//    reads, and of each symmetry. One more profile includes TILT data.
// 5. ies_tilt_fuzzer: a profile of each form of the TILT line, and a TILT
//    file.
// 6. checkpoint_fuzzer: two checkpoints, as WriteCheckpoint writes them into
//    the file in memory of fuzz/memory_exr.h:
//    - the checkpoint of tests/coordinator/checkpoint/, of three products;
//    - a checkpoint of a single product at the default time.
//
// Usage: umbra_fuzz_seeds DIR

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "fuzz.h"
#include "handshake.h"
#include "memory_exr.h"
#include "replay_connection.h"
#include "umbra/base/bridge/mdns/records.h"
#include "umbra/base/core/build.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/machine/system_figures.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/checkpoint/checkpoint_file.h"
#include "umbra/network/protocol/film_sender.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/message.h"

namespace umbra::fuzz {
namespace {

using base::identity::kNoRenderNode;
using base::identity::RenderNodeId;
using base::quantity::FrameIndex;
using base::quantity::PassCount;
using base::quantity::PassIndex;
using base::quantity::ProductIndex;
using base::quantity::SampleCount;
using network::transport::Greeting;
using network::transport::kControlRole;
using network::transport::MessageKind;

// The passes [first, end).
contract::film::PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// Zone passes of two zones: 4 passes of the image tiles 0 to 2, and 2 of the
// image tiles 3 to 4.
contract::film::ZonePasses TwoZones() {
  contract::film::ZonePasses passes({.first = base::quantity::ImageTileIndex(0),
                                     .end = base::quantity::ImageTileIndex(3)},
                                    PassCount(4));
  passes.Add({.first = base::quantity::ImageTileIndex(3),
              .end = base::quantity::ImageTileIndex(5)},
             PassCount(2));
  return passes;
}

// `passes` passes in the one image tile of an image of at most 16 × 16 pixels,
// as every product of the checkpoints is.
contract::film::ZonePasses InOneImageTile(std::uint32_t passes) {
  return {{.first = base::quantity::ImageTileIndex(0),
           .end = base::quantity::ImageTileIndex(1)},
          PassCount(passes)};
}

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
const T& Encoded(const std::expected<T, base::core::Error>& encoded) {
  Require(encoded.has_value(), "a seed encodes");
  return *encoded;
}

// Writes the mDNS messages into `dir`.
void WriteMdnsSeeds(const std::filesystem::path& dir) {
  using base::bridge::mdns::Instance;
  // umbra's service type, written out. Discovery owns it, but the seeds link
  // only the bridge.
  constexpr std::string_view kServiceType = "_umbra._tcp.local.";
  const Instance full{
      .service_type = std::string(kServiceType),
      .name = "render-01",
      .host = base::identity::HostName("render-01"),
      .port = base::identity::Port{7300},
      .addresses = {{.octets = {10, 0, 0, 5}}, {.octets = {192, 168, 1, 7}}},
      .txt = {{.key = "version", .value = "2"}, {.key = "gpu", .value = ""}},
  };
  const Instance bare{
      .service_type = std::string(kServiceType),
      .name = "worker",
      .host = base::identity::HostName("node"),
      .port = base::identity::Port{1},
      .addresses = {},
      .txt = {},
  };
  WriteSeed(dir, "query",
            Encoded(base::bridge::mdns::EncodeQuery(kServiceType)));
  WriteSeed(dir, "probe", Encoded(base::bridge::mdns::EncodeProbe(full)));
  WriteSeed(dir, "announcement",
            Encoded(base::bridge::mdns::EncodeAnnouncement(full)));
  WriteSeed(dir, "goodbye", Encoded(base::bridge::mdns::EncodeGoodbye(full)));
  WriteSeed(dir, "bare-probe", Encoded(base::bridge::mdns::EncodeProbe(bare)));
  WriteSeed(dir, "bare-announcement",
            Encoded(base::bridge::mdns::EncodeAnnouncement(bare)));
}

// Sends `greeting` on `connection`, which records it. The message is of
// `kind`, kHello or kWelcome, and framed as the handshake frames it.
void Greet(ReplayConnection& connection, MessageKind kind,
           const Greeting& greeting) {
  Require(
      network::transport::SendGreeting(connection, kind, greeting).has_value(),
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
  const base::core::Build build = RecordedBuild();
  const std::array<std::byte, 8> small{};
  struct Stream {
    std::string_view name;
    MessageKind kind;
    Greeting greeting;
  };
  // The token's messages, as two ends that hold one token send them. The
  // parsers read their bytes, not their proofs.
  network::transport::Nonce nonce{};
  nonce.fill(std::byte{0x5a});
  network::transport::Proof proof{};
  proof.fill(std::byte{0xa5});
  const network::transport::Challenge challenge{
      .token = network::transport::TokenHeld::kYes, .nonce = nonce};
  const network::transport::Answer answer{
      .token = network::transport::TokenHeld::kYes,
      .nonce = nonce,
      .proof = proof};
  const auto sent = [](const std::expected<void, base::core::Error>& result) {
    Require(result.has_value(), "a message of the token is sent");
  };
  for (const Stream& stream : {
           Stream{"hello-control",
                  MessageKind::kHello,
                  {.role = kControlRole,
                   .render_node = kNoRenderNode,
                   .build = build,
                   .host = base::identity::HostName("render-01")}},
           Stream{"hello-no-host",
                  MessageKind::kHello,
                  {.role = kControlRole,
                   .render_node = kNoRenderNode,
                   .build = build,
                   .host = {}}},
           Stream{"welcome-control",
                  MessageKind::kWelcome,
                  {.role = kControlRole,
                   .render_node = RenderNodeId{1},
                   .build = build,
                   .host = {}}},
           Stream{"refusal-build",
                  MessageKind::kWelcome,
                  {.role = kControlRole,
                   .render_node = kNoRenderNode,
                   .build = {.version = build.version, .commit = "another"},
                   .host = {}}},
       }) {
    ReplayConnection connection;
    Greet(connection, stream.kind, stream.greeting);
    if (stream.kind == MessageKind::kHello) {
      sent(network::transport::SendAnswer(connection, answer));
    } else if (stream.greeting.render_node != kNoRenderNode) {
      sent(network::transport::SendChallenge(connection, challenge));
      sent(network::transport::SendVerdict(
          connection,
          {.verdict = network::transport::Verdict::kAccepted, .proof = proof}));
    }
    WriteStream(dir, stream.name, connection);
  }
  ReplayConnection refused;
  Greet(refused, MessageKind::kWelcome,
        {.role = kControlRole,
         .render_node = RenderNodeId{1},
         .build = build,
         .host = {}});
  sent(network::transport::SendChallenge(
      refused, {.token = network::transport::TokenHeld::kNo, .nonce = nonce}));
  sent(network::transport::SendVerdict(
      refused, {.verdict = network::transport::Verdict::kTokenUnexpected}));
  WriteStream(dir, "refusal-token", refused);
  ReplayConnection run;
  Greet(run, MessageKind::kHello,
        {.role = kControlRole,
         .render_node = kNoRenderNode,
         .build = build,
         .host = base::identity::HostName("render-01")});
  sent(network::transport::SendAnswer(run, answer));
  Send(run, MessageKind::kReady, small);
  Send(run, MessageKind::kHeartbeat);
  Send(run, MessageKind::kZoneRequest, small);
  Send(run, MessageKind::kCommitted, small);
  Send(run, MessageKind::kFilmHeader, small);
  Send(run, MessageKind::kBye, small);
  Send(run, MessageKind::kEnd);
  WriteStream(dir, "control-run", run);
}

// Writes into `dir`, as `name`, a seed of remote_protocol_fuzzer. The seed
// is the number of `kind`, then `payload`.
void WriteMessageSeed(const std::filesystem::path& dir, std::string_view name,
                      MessageKind kind, std::span<const std::byte> payload) {
  std::vector<std::byte> seed{std::byte{static_cast<std::uint8_t>(kind)}};
  seed.insert(seed.end(), payload.begin(), payload.end());
  WriteSeed(dir, name, seed);
}

// Writes into `dir`, as `name`, the seed of `message`, of `kind`.
// network::protocol::Send encodes the message.
template <typename T>
void WriteRemoteSeed(const std::filesystem::path& dir, std::string_view name,
                     MessageKind kind, const T& message) {
  ReplayConnection connection;
  Require(network::protocol::Send(connection, message).has_value(),
          "a message is sent");
  WriteMessageSeed(dir, name, kind, connection.SentPayload());
}

// The figures of a frame of a render node of one device.
network::protocol::RenderNodeFigures FiguresOfAFrame() {
  network::protocol::RenderNodeFigures figures;
  figures.frame = FrameIndex(2);
  figures.devices.push_back({
      .name = "cpu0",
      .fit = contract::metric::CommitFit::kFits,
      .commit = {},
      .products = {{.passes = PassCount(4),
                    .batches = base::quantity::BatchCount(1),
                    .batch_time = {},
                    .time = {},
                    .waiting = {},
                    .dropped_samples = base::quantity::SampleTotal(0),
                    .rays = {}}},
      .waiting = {},
  });
  figures.scene_file_system = {
      .kind = base::machine::FileSystemKind::kLocalDisk,
      .type = "ext4",
  };
  return figures;
}

// The figures of a frame under a CPU limit of 2.5 CPUs, which stopped the
// render node in 3 of 12 periods.
network::protocol::RenderNodeFigures FiguresUnderACpuLimit() {
  network::protocol::RenderNodeFigures figures = FiguresOfAFrame();
  figures.system.cpu_limit = 2.5;
  figures.system.quota_periods = {
      .passed = base::machine::QuotaPeriodCount(12),
      .throttled = base::machine::QuotaPeriodCount(3)};
  return figures;
}

// Returns the live figures of one device in a heartbeat, each present.
base::machine::LiveFigures HeartbeatFiguresOfADevice() {
  return {
      .waited = std::chrono::milliseconds(250),
      .memory_used = base::quantity::kGiB,
      .memory_total = base::quantity::Bytes(std::uint64_t{8} << 30U),
      .slowdown = base::machine::Slowdown::kNone,
      .busy = base::quantity::Fraction(0.75F),
      .throttled = base::quantity::Fraction(),
      .others = base::quantity::Fraction(0.125F),
  };
}

// Writes the messages of a learning phase into `dir`.
void WriteLearningSeeds(const std::filesystem::path& dir) {
  WriteRemoteSeed(dir, "learn", MessageKind::kLearn,
                  network::protocol::LearnRound{
                      .frame = FrameIndex(2),
                      .round = contract::pass::RoundIndex(1),
                      .products = {ProductIndex(0), ProductIndex(2)},
                      .images = contract::pass::ImageUse::kDisplay});
  WriteRemoteSeed(dir, "field", MessageKind::kField,
                  network::protocol::FieldChunk{
                      .frame = FrameIndex(2),
                      .use = network::protocol::FieldUse::kLearning,
                      .part = network::protocol::ChunkPart::kMore,
                      .bytes = std::vector<std::byte>(64, std::byte{0x5a})});
  WriteRemoteSeed(dir, "field-unguided", MessageKind::kField,
                  network::protocol::FieldChunk{
                      .frame = FrameIndex(2),
                      .use = network::protocol::FieldUse::kRendering,
                      .part = network::protocol::ChunkPart::kLast,
                      .bytes = {}});
  const contract::pass::LightSample near{
      .position = base::math::Pointf<base::math::World>(1.0F, 2.0F, 3.0F),
      .direction = base::math::Vectorf<base::math::World>(0.0F, 1.0F, 0.0F),
      .light = 0.5F,
      .density = 0.25F,
      .distance = base::quantity::Meters<float>(2.0F),
  };
  contract::pass::LightSample far = near;
  far.distance =
      base::quantity::Meters<float>(std::numeric_limits<float>::infinity());
  WriteRemoteSeed(dir, "samples", MessageKind::kSamples,
                  network::protocol::SampleChunk{
                      .frame = FrameIndex(2),
                      .round = contract::pass::RoundIndex(0),
                      .traced = PassCount(8),
                      .part = network::protocol::ChunkPart::kLast,
                      .samples = {near, far}});
  WriteRemoteSeed(dir, "small-image", MessageKind::kSmallImage,
                  network::protocol::SmallImageChunk{
                      .frame = FrameIndex(2),
                      .round = contract::pass::RoundIndex(1),
                      .product = ProductIndex(0),
                      .part = network::protocol::ChunkPart::kLast,
                      .pixels = {0.25F, 0.5F, 0.125F, 1.0F}});
}

// Writes the messages of a run into `dir`.
void WriteRemoteSeeds(const std::filesystem::path& dir) {
  const network::protocol::ProductFrame product{.frame = FrameIndex(2),
                                                .product = ProductIndex(1)};
  WriteRemoteSeed(
      dir, "run", MessageKind::kRun,
      network::protocol::RunMessage{
          .scene = "/scenes/shot.usda",
          .settings = "",
          .kind = contract::metric::DeviceKind::kGpu,
          .time_codes = {base::quantity::TimeCode(1.0), std::nullopt}});
  WriteRemoteSeed(
      dir, "ready", MessageKind::kReady,
      network::protocol::NodeReady{
          .devices = {{.name = "cpu0",
                       .kind = contract::metric::DeviceKind::kCpu,
                       .memory_bytes = base::quantity::kKiB}},
          .identity = {.layers = {{.identifier = "shot.usda", .sha1 = "ab"}},
                       .color_config = {.source = "builtin", .sha1 = "cd"}},
          .load_time = std::chrono::nanoseconds(5),
          .compile_time = std::nullopt,
          .origin = network::protocol::NodeOrigin::kForked});
  WriteRemoteSeed(dir, "refusal", MessageKind::kRefused,
                  network::protocol::Refusal{.reason = "another stage"});
  WriteRemoteSeed(dir, "frame", MessageKind::kFrame,
                  network::protocol::FrameAnnouncement{
                      .frame = FrameIndex(2),
                      .time_code = base::quantity::TimeCode(24.0),
                      .products = {"beauty.exr"},
                      .guiding = network::protocol::FrameGuiding::kGuided});
  WriteRemoteSeed(dir, "committed", MessageKind::kCommitted,
                  network::protocol::CommittedFrame{
                      .frame = FrameIndex(2),
                      .devices = {{.fit = network::protocol::DeviceFit::kFits,
                                   .held_bytes = base::quantity::Bytes(64),
                                   .held_by_kind = {}},
                                  {.fit = network::protocol::DeviceFit::kSatOut,
                                   .held_bytes = base::quantity::Bytes(0),
                                   .held_by_kind = {}}},
                      .views = {{}},
                      .host_copies = {}});
  WriteRemoteSeed(dir, "request", MessageKind::kZoneRequest,
                  network::protocol::ZoneRequest{.frame = FrameIndex(2)});
  WriteRemoteSeed(dir, "zone", MessageKind::kZone,
                  network::protocol::HandedZone{
                      .product = product,
                      .zone = {.first = base::quantity::ImageTileIndex(0),
                               .end = base::quantity::ImageTileIndex(510)},
                      .passes = Passes(4, 8),
                      .film_interval = network::protocol::kFirstFilmInterval});
  WriteRemoteSeed(dir, "passes-lost", MessageKind::kPassesLost,
                  network::protocol::PassesLost{
                      .product = product,
                      .passes = TwoZones(),
                      .finished = base::quantity::ImageTilePassTotal(1),
                  });
  WriteRemoteSeed(dir, "film-ready", MessageKind::kFilmReady,
                  network::protocol::FilmReady{.product = product});
  WriteRemoteSeed(dir, "film-grant", MessageKind::kFilmSend,
                  network::protocol::FilmGrant{.product = product});
  WriteRemoteSeed(dir, "heartbeat", MessageKind::kHeartbeat,
                  network::protocol::NodeHeartbeat{
                      .frame = FrameIndex(2),
                      .finished = {base::quantity::ImageTilePassTotal(4),
                                   base::quantity::ImageTilePassTotal(0)},
                      .devices = {HeartbeatFiguresOfADevice()},
                      .sampled_disk = std::chrono::milliseconds(250),
                      .sampled_network = std::chrono::nanoseconds(0),
                      .compiling = std::nullopt,
                  });
  WriteRemoteSeed(dir, "heartbeat-no-sampler", MessageKind::kHeartbeat,
                  network::protocol::NodeHeartbeat{
                      .frame = FrameIndex(2),
                      .finished = {base::quantity::ImageTilePassTotal(4)},
                      .devices = {HeartbeatFiguresOfADevice()},
                      .sampled_disk = std::nullopt,
                      .sampled_network = std::nullopt,
                      .compiling = std::nullopt,
                  });
  WriteRemoteSeed(dir, "heartbeat-not-ready", MessageKind::kHeartbeat,
                  network::protocol::NodeHeartbeat{
                      .frame = FrameIndex(0),
                      .finished = {},
                      .devices = {},
                      .sampled_disk = std::chrono::milliseconds(40),
                      .sampled_network = std::chrono::milliseconds(10),
                      .compiling = std::nullopt,
                  });
  WriteRemoteSeed(dir, "figures-cpu-limit", MessageKind::kFigures,
                  FiguresUnderACpuLimit());
  WriteRemoteSeed(dir, "figures", MessageKind::kFigures, FiguresOfAFrame());
  WriteRemoteSeed(
      dir, "bye", MessageKind::kBye,
      network::protocol::NodeBye{.cause = network::protocol::LeaveCause::kAsked,
                                 .reason = "suspended",
                                 .message = "",
                                 .figures = FiguresOfAFrame()});
  WriteRemoteSeed(dir, "bye-failed", MessageKind::kBye,
                  network::protocol::NodeBye{
                      .cause = network::protocol::LeaveCause::kProblem,
                      .reason = "a device failed",
                      .message = "out of memory",
                      .figures = std::nullopt});
  WriteLearningSeeds(dir);
  // Five image tiles of one pixel each, in a row: those of TwoZones().
  const contract::film::FilmImageTiles tiles(
      {.first = {0, 0}, .end = {5, 1}}, {1, 1},
      contract::product::ImageTileOrder::kScanline);
  const std::vector<float> counts(5, 4.0F);
  std::vector<float> means(20, 0.5F);
  const std::array planes = {contract::product::FilmVar{
      .source = contract::product::VarSource::kColor,
      .pixels = means,
      .channels = base::quantity::ChannelCount(4),
  }};
  network::protocol::FilmSender film(product, TwoZones(), tiles, counts,
                                     planes);
  for (const auto& [name, kind] :
       {std::pair{"film-header", MessageKind::kFilmHeader},
        std::pair{"film-chunk", MessageKind::kFilmChunk}}) {
    ReplayConnection connection;
    Require(film.SendNext(connection).has_value(), "a film's message is sent");
    WriteMessageSeed(dir, name, kind, connection.SentPayload());
  }
}

// Writes `text` to the file `name` of `dir`, which exists.
void WriteTextSeed(const std::filesystem::path& dir, std::string_view name,
                   std::string_view text) {
  WriteSeed(dir, name, std::as_bytes(std::span(text)));
}

// The header of a profile, before its TILT line, as tests/render/frontend/ies/
// writes it.
constexpr std::string_view kIesHeader =
    "IESNA:LM-63-2002\r\n[TEST] tilt\r\n[MANUFAC] umbra\r\n";

// What follows the TILT data of a profile: its photometry.
constexpr std::string_view kIesPhotometry =
    "1 1000 1 2 1 1 2 0 0 0\n1 1 100\n0 90\n0\n100 50\n";

// Writes the IES profiles into `dir`.
void WriteIesProfileSeeds(const std::filesystem::path& dir) {
  // One horizontal angle: the profile is symmetric about its axis.
  WriteTextSeed(dir, "axis",
                "IESNA:LM-63-2002\n[TEST] umbra\nTILT=NONE\n"
                "1 1000 1 3 1 1 2 0 0 0\n1 1 100\n0 45 90\n0\n100 80 50\n");
  WriteTextSeed(dir, "quadrant",
                "IESNA:LM-63-2002\nTILT=NONE\n"
                "1 1000 1 2 3 1 2 0 0 0\n1 1 100\n0 90\n0 45 90\n"
                "100 50\n90 40\n80 30\n");
  WriteTextSeed(dir, "plane",
                "IESNA:LM-63-2002\nTILT=NONE\n"
                "1 1000 1 2 3 1 2 0 0 0\n1 1 100\n0 180\n0 90 180\n"
                "100 50\n90 40\n80 30\n");
  WriteTextSeed(dir, "rotated-plane",
                "IESNA:LM-63-2002\nTILT=NONE\n"
                "1 1000 1 2 3 1 2 0 0 0\n1 1 100\n0 90\n90 180 270\n"
                "100 50\n90 40\n80 30\n");
  // 0 to 270 degrees. The step to 360 is missing.
  WriteTextSeed(dir, "full",
                "IESNA:LM-63-2002\nTILT=NONE\n"
                "1 1000 1 2 4 1 2 0 0 0\n1 1 100\n0 90\n0 90 180 270\n"
                "100 50\n90 40\n80 30\n90 40\n");
  WriteTextSeed(dir, "type-b",
                "IESNA:LM-63-2002\nTILT=NONE\n"
                "1 1000 1 2 3 2 2 0 0 0\n1 1 100\n0 90\n-90 0 90\n"
                "100 50\n90 40\n80 30\n");
  WriteTextSeed(
      dir, "included-tilt",
      std::format("{}TILT=INCLUDE\r\n1\r\n3\r\n0, 90 ,180\r\n1.0 0.6\r\n"
                  "0.2\r\n{}",
                  kIesHeader, kIesPhotometry));
}

// Writes the profiles of each form of the TILT line, and a TILT file, into
// `dir`.
void WriteIesTiltSeeds(const std::filesystem::path& dir) {
  WriteTextSeed(dir, "none",
                std::format("{}TILT=NONE\r\n{}", kIesHeader, kIesPhotometry));
  WriteTextSeed(dir, "included",
                std::format("{}TILT=INCLUDE\r\n1\r\n3\r\n0, 90 ,180\r\n"
                            "1.0 0.6\r\n0.2\r\n{}",
                            kIesHeader, kIesPhotometry));
  WriteTextSeed(
      dir, "file-name",
      std::format("{}TILT= lamp tilt.dat \r\n{}", kIesHeader, kIesPhotometry));
  WriteTextSeed(dir, "file", "1\n3\n0 90 180\n1 0.6 0.2\n");
}

// A var of `channels` values per pixel over `pixels` pixels, which differ.
coordinator::checkpoint::CheckpointVar CheckpointVarOf(std::string name,
                                                       std::uint32_t channels,
                                                       std::size_t pixels) {
  coordinator::checkpoint::CheckpointVar var{
      .name = std::move(name),
      .channels = base::quantity::ChannelCount(channels),
      .value = contract::product::FilmValue::kAsShown,
      .means = {}};
  for (std::size_t index = 0; index < pixels * channels; ++index) {
    var.means.push_back(0.25F * static_cast<float>(index));
  }
  return var;
}

// Writes into `dir`, as `name`, the checkpoint of `frame`.
void WriteCheckpointSeed(
    const std::filesystem::path& dir, std::string_view name,
    const coordinator::checkpoint::CheckpointFrame& frame) {
  const coordinator::checkpoint::CheckpointIdentity identity{
      .build = {.version = "1.4.0", .commit = "8bf805a"},
      .scene = "/shots/shot010.usda",
      .settings = "/Render/final",
      .kind = contract::metric::DeviceKind::kGpu,
      .layers = {{.identifier = "/shots/shot010.usda",
                  .sha1 = "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
                 {.identifier = "anon:0x5634:session.usda",
                  .sha1 = "a9993e364706816aba3e25717850c26c9cd0d89d"}},
      .color_config = {.source = "ocio://cg-config-latest",
                       .sha1 = "84983e441c3bd26ebaae4aa1f95129e5e54670f1"},
  };
  Require(coordinator::checkpoint::WriteCheckpoint(name, identity, frame)
              .has_value(),
          "a checkpoint is written");
  WriteSeed(dir, name, ExrFile());
}

// Writes the checkpoints into `dir`.
void WriteCheckpointSeeds(const std::filesystem::path& dir) {
  const coordinator::checkpoint::CheckpointProduct beauty{
      .file = "beauty.1001.exr",
      .resolution = {4, 2},
      .data_origin = {0, 0},
      .data_size = {4, 2},
      .samples_per_pixel = SampleCount(16),
      .passes = InOneImageTile(8),
      .view = {},
      .samples = std::vector<float>(8, 8.0F),
      .vars = {CheckpointVarOf("color", 4, 8), CheckpointVarOf("albedo", 3, 8)},
  };
  const coordinator::checkpoint::CheckpointProduct depth{
      .file = "depth.1001.exr",
      .resolution = {2, 3},
      .data_origin = {1, 1},
      .data_size = {1, 2},
      .samples_per_pixel = SampleCount(8),
      .passes = InOneImageTile(8),
      .view = {},
      .samples = std::vector<float>(2, 8.0F),
      .vars = {CheckpointVarOf("depth", 1, 2)},
  };
  coordinator::checkpoint::CheckpointProduct waiting = depth;
  waiting.file.clear();
  waiting.passes = {};
  WriteCheckpointSeed(
      dir, "frame",
      {.time_code = base::quantity::TimeCode(1001.0),
       .products = {beauty, depth, waiting},
       .files = {{.path = "/textures/wood.exr",
                  .bytes = base::quantity::kMiB,
                  .modified = std::chrono::sys_time<std::chrono::nanoseconds>(
                      std::chrono::nanoseconds(1'700'000'000'123'456'789))},
                 {.path = "/textures/<UDIM>.exr",
                  .bytes = base::quantity::Bytes(0),
                  .modified = {}}}});
  WriteCheckpointSeed(
      dir, "default-time",
      {.time_code = std::nullopt, .products = {depth}, .files = {}});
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
  umbra::fuzz::WriteCorpus(root, "ies_profile_fuzzer",
                           umbra::fuzz::WriteIesProfileSeeds);
  umbra::fuzz::WriteCorpus(root, "ies_tilt_fuzzer",
                           umbra::fuzz::WriteIesTiltSeeds);
  umbra::fuzz::WriteCorpus(root, "checkpoint_fuzzer",
                           umbra::fuzz::WriteCheckpointSeeds);
  return 0;
}
