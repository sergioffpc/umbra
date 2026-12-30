// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the messages that a coordinator node and a render node send each other
// (include/umbra/network/protocol/protocol.h). Most tests send a message
// through a connection in memory, and read it at the other end. They check five
// properties:
//
// - Each message reads back as it was sent. So the two ends agree on what was
//   said.
// - A message read from the wire is sent again as the same bytes. So reading
//   loses nothing.
// - The planes of a partial film arrive as one row of floats in the film's
//   order, wherever its chunks cut them. So each number lands in its pixel.
// - A partial film carries the pixels of the image tiles of its zones, and
//   no other.
// - A payload that is cut short, has bytes left over, or holds a value that
//   makes no sense is refused. So a broken message is never taken for another.
// - A zone, a heartbeat and a leave cross as the bytes that the wire format
//   gives (src/network/protocol/wire.h). The tests write those bytes by hand.
//   A writer and a reader that shared one mistake would agree with each other,
//   and these tests would still catch them.

#include "umbra/network/protocol/protocol.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "send_film.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/machine/file_system.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/math/projection.h"
#include "umbra/base/math/spaces.h"
#include "umbra/base/math/transform.h"
#include "umbra/base/math/values.h"
#include "umbra/base/quantity/fraction.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/product_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/ray_counts.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/network/protocol/chunks.h"
#include "umbra/network/protocol/learning_messages.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"

namespace umbra::network::protocol {
namespace {

using ::umbra::base::quantity::FrameIndex;
using ::umbra::base::quantity::ImageTilePassTotal;
using ::umbra::base::quantity::PassCount;
using ::umbra::base::quantity::PassIndex;
using ::umbra::base::quantity::ProductIndex;
using ::umbra::network::transport::MessageKind;
using ::umbra::network::transport::ReceiveStatus;

// Whether a product frame is written from a `Frame` and a `Product`, in
// that order.
template <typename Frame, typename Product>
concept NamesAProductFrame =
    requires(Frame frame, Product product) { ProductFrame{frame, product}; };

// A product frame is a frame's index, then a product's.
static_assert(NamesAProductFrame<FrameIndex, ProductIndex>);
// The two do not swap.
static_assert(!NamesAProductFrame<ProductIndex, FrameIndex>);
// A raw number is neither, and a pass's index is no frame's.
static_assert(!NamesAProductFrame<std::uint32_t, std::uint32_t>);
static_assert(!NamesAProductFrame<FrameIndex, std::uint32_t>);
static_assert(!NamesAProductFrame<std::uint32_t, ProductIndex>);
static_assert(!NamesAProductFrame<PassIndex, ProductIndex>);
static_assert(!std::is_constructible_v<ProductFrame, ProductIndex, FrameIndex>);
static_assert(
    !std::is_constructible_v<ProductFrame, std::uint32_t, std::uint32_t>);
// A heartbeat counts passes of image tiles, and a zone names passes by their
// indices.
static_assert(std::is_same_v<decltype(NodeHeartbeat::finished),
                             std::vector<ImageTilePassTotal>>);
static_assert(
    std::is_same_v<decltype(contract::film::PassBatch::first), PassIndex>);

// The bytes of `values`, in order.
std::vector<std::byte> BytesOf(std::initializer_list<std::uint8_t> values) {
  std::vector<std::byte> bytes;
  for (const std::uint8_t value : values) {
    bytes.push_back(std::byte{value});
  }
  return bytes;
}

// The product frame of frame `frame` and product `product`.
ProductFrame At(std::uint32_t frame, std::uint32_t product) {
  return {.frame = FrameIndex(frame), .product = ProductIndex(product)};
}

// The passes [first, end).
contract::film::PassBatch Passes(std::uint32_t first, std::uint32_t end) {
  return {.first = PassIndex(first), .end = PassIndex(end)};
}

// The zone of the image tiles [first, end).
contract::product::Zone ZoneOf(std::uint32_t first, std::uint32_t end) {
  return {.first = base::quantity::ImageTileIndex(first),
          .end = base::quantity::ImageTileIndex(end)};
}

// Returns the payload of the next message on `connection`. The message
// must be of `kind`.
std::vector<std::byte> Next(transport::Connection& connection,
                            MessageKind kind) {
  const auto received = connection.Receive(std::chrono::milliseconds(0));
  EXPECT_TRUE(received.has_value());
  if (!received.has_value()) {
    return {};
  }
  EXPECT_EQ(received->status, ReceiveStatus::kMessage);
  EXPECT_EQ(received->kind, kind);
  return {received->payload.begin(), received->payload.end()};
}

// The passes a device of a render node lost read back as sent: the product
// frame, the passes of each zone, and the passes of them the device finished.
// A loss of a zone of no pass is malformed.
TEST(ProtocolTest, LostPassesReadBackAsSent) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  contract::film::ZonePasses passes(ZoneOf(0, 3), PassCount(5));
  passes.Add(ZoneOf(5, 6), PassCount(1));
  const PassesLost sent{
      .product = At(3, 1),
      .passes = passes,
      .finished = ImageTilePassTotal(4),
  };
  ASSERT_TRUE(Send(*pair.render_node, sent).has_value());

  const auto lost =
      ReadPassesLost(Next(*pair.coordinator_node, MessageKind::kPassesLost));
  ASSERT_TRUE(lost.has_value()) << lost.error().message();
  EXPECT_EQ(lost->product, sent.product);
  EXPECT_EQ(lost->passes, sent.passes);
  EXPECT_EQ(lost->finished, ImageTilePassTotal(4));

  // The product frame, one zone [0, 1) of no pass, and no pass finished.
  const std::vector<std::byte> no_pass =
      BytesOf({3, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
               1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
  EXPECT_FALSE(ReadPassesLost(no_pass).has_value());
}

// A zone as LostPayloadOf writes it, and its count of passes.
struct ZoneOnTheWire {
  contract::product::Zone zone;
  std::uint64_t passes = 0;
};

// The payload of a kPassesLost message of product frame (0, 0) whose zones
// are `zones`, in that order, with no pass finished.
std::vector<std::byte> LostPayloadOf(
    std::initializer_list<ZoneOnTheWire> zones) {
  std::vector<std::byte> bytes(8);
  const auto put = [&bytes](auto value) {
    const auto raw = std::bit_cast<std::array<std::byte, sizeof(value)>>(value);
    bytes.insert(bytes.end(), raw.begin(), raw.end());
  };
  put(static_cast<std::uint64_t>(zones.size()));
  for (const ZoneOnTheWire& zone : zones) {
    put(zone.zone.first.Value());
    put(zone.zone.end.Value());
    put(zone.passes);
  }
  put(std::uint64_t{0});
  return bytes;
}

// Zones cross sorted and apart, as a ZonePasses holds them, each with one
// pass at least. Zones that come out of order or overlap, an empty zone, a
// zone of no pass, a count of passes past 32 bits, and two zones that meet
// with as many passes, which a ZonePasses holds as one, are malformed. Zones
// that meet with other counts are apart.
TEST(ProtocolTest, ZonesOutOfOrderOverlappingOrEmptyAreMalformed) {
  const auto apart =
      ReadPassesLost(LostPayloadOf({{.zone = ZoneOf(0, 2), .passes = 1},
                                    {.zone = ZoneOf(2, 4), .passes = 2}}));
  ASSERT_TRUE(apart.has_value()) << apart.error().message();
  contract::film::ZonePasses expected(ZoneOf(0, 2), PassCount(1));
  expected.Add(ZoneOf(2, 4), PassCount(2));
  EXPECT_EQ(apart->passes, expected);
  EXPECT_FALSE(
      ReadPassesLost(LostPayloadOf({{.zone = ZoneOf(2, 4), .passes = 1},
                                    {.zone = ZoneOf(0, 2), .passes = 1}}))
          .has_value());
  EXPECT_FALSE(
      ReadPassesLost(LostPayloadOf({{.zone = ZoneOf(0, 3), .passes = 1},
                                    {.zone = ZoneOf(2, 4), .passes = 2}}))
          .has_value());
  EXPECT_FALSE(
      ReadPassesLost(LostPayloadOf({{.zone = ZoneOf(0, 2), .passes = 1},
                                    {.zone = ZoneOf(2, 4), .passes = 1}}))
          .has_value());
  EXPECT_FALSE(
      ReadPassesLost(LostPayloadOf({{.zone = ZoneOf(3, 3), .passes = 1}}))
          .has_value());
  EXPECT_FALSE(
      ReadPassesLost(LostPayloadOf({{.zone = ZoneOf(0, 2), .passes = 0}}))
          .has_value());
  EXPECT_FALSE(
      ReadPassesLost(LostPayloadOf({{.zone = ZoneOf(0, 2),
                                     .passes = std::uint64_t{1} << 32U}}))
          .has_value());
}

// A run message reads back as sent. Its scene, settings, kind of device, image
// tile order, time codes and crop all arrive, an absent time code included.
TEST(ProtocolTest, ARunReadsBackAsSent) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const RunMessage sent{
      .scene = "/shots/010/scene.usda",
      .settings = "/Render/final",
      .kind = contract::metric::DeviceKind::kGpu,
      .image_tile_order = contract::product::ImageTileOrder::kSpiral,
      .time_codes = {std::nullopt, base::quantity::TimeCode(1001.0),
                     base::quantity::TimeCode(1001.5)},
      .crop = contract::product::Crop{.size = {37, 21}, .offset = {-13, 7}},
  };
  ASSERT_TRUE(Send(*pair.coordinator_node, sent).has_value());

  const auto run = ReadRun(Next(*pair.render_node, MessageKind::kRun));
  ASSERT_TRUE(run.has_value()) << run.error().message();
  EXPECT_EQ(run->scene, sent.scene);
  EXPECT_EQ(run->settings, sent.settings);
  EXPECT_EQ(run->kind, contract::metric::DeviceKind::kGpu);
  EXPECT_EQ(run->image_tile_order, contract::product::ImageTileOrder::kSpiral);
  EXPECT_EQ(run->time_codes, sent.time_codes);
  EXPECT_EQ(run->crop, sent.crop);
}

// A run without a crop reads back without one.
TEST(ProtocolTest, ARunWithoutACropReadsBackWithoutOne) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.coordinator_node, RunMessage{.scene = "/scene.usda",
                                              .settings = "/Render",
                                              .time_codes = {std::nullopt}})
          .has_value());

  const auto run = ReadRun(Next(*pair.render_node, MessageKind::kRun));
  ASSERT_TRUE(run.has_value()) << run.error().message();
  EXPECT_EQ(run->crop, std::nullopt);
}

// A join reads back with its devices and its stage identity. A render
// node of two GPUs joins with two layers and an OpenColorIO config.
// The devices, the layers' digests and the load time arrive.
TEST(ProtocolTest, AJoinReadsBackWithItsDevicesAndItsIdentity) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.render_node,
           NodeReady{
               .devices = {{.name = "gpu0",
                            .kind = contract::metric::DeviceKind::kGpu,
                            .memory_bytes = base::quantity::Bytes(64)},
                           {.name = "gpu1",
                            .kind = contract::metric::DeviceKind::kGpu,
                            .memory_bytes = base::quantity::Bytes(24)}},
               .identity =
                   {.layers = {{.identifier = "/shots/a.usda", .sha1 = "aaaa"},
                               {.identifier = "anon:0x1", .sha1 = "bbbb"}},
                    .color_config = {.source = "/ocio/config.ocio",
                                     .sha1 = "cccc"}},
               .load_time = std::chrono::nanoseconds(1'500'000'001),
               .compile_time = std::chrono::nanoseconds(8'120'000'003),
           })
          .has_value());

  const auto join =
      ReadReady(Next(*pair.coordinator_node, MessageKind::kReady));
  ASSERT_TRUE(join.has_value()) << join.error().message();
  ASSERT_EQ(join->devices.size(), 2U);
  EXPECT_EQ(join->devices.at(1).name, "gpu1");
  EXPECT_EQ(join->devices.at(1).kind, contract::metric::DeviceKind::kGpu);
  EXPECT_EQ(join->devices.at(1).memory_bytes, base::quantity::Bytes(24));
  ASSERT_EQ(join->identity.layers.size(), 2U);
  EXPECT_EQ(join->identity.layers.at(1).identifier, "anon:0x1");
  EXPECT_EQ(join->identity.layers.at(1).sha1, "bbbb");
  EXPECT_EQ(join->identity.color_config.source, "/ocio/config.ocio");
  EXPECT_EQ(join->identity.color_config.sha1, "cccc");
  EXPECT_EQ(join->load_time, std::chrono::nanoseconds(1'500'000'001));
  EXPECT_EQ(join->compile_time, std::chrono::nanoseconds(8'120'000'003));
}

// A join says how the render node came to the run. The render node that
// `umbra render` starts on its own machine reads back as forked, and one
// that says nothing as joined.
TEST(ProtocolTest, AJoinSaysWhetherTheCoordinatorNodeStartedIt) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  NodeReady forked_ready;
  forked_ready.origin = NodeOrigin::kForked;
  ASSERT_TRUE(Send(*pair.render_node, forked_ready).has_value());
  ASSERT_TRUE(Send(*pair.render_node, NodeReady{}).has_value());

  const auto forked =
      ReadReady(Next(*pair.coordinator_node, MessageKind::kReady));
  ASSERT_TRUE(forked.has_value()) << forked.error().message();
  EXPECT_EQ(forked->origin, NodeOrigin::kForked);
  const auto joined =
      ReadReady(Next(*pair.coordinator_node, MessageKind::kReady));
  ASSERT_TRUE(joined.has_value()) << joined.error().message();
  EXPECT_EQ(joined->origin, NodeOrigin::kJoined);
  EXPECT_EQ(joined->compile_time, std::nullopt);
}

// A frame says whether its products wait for a guiding field. A frame
// announced as guided reads back guided, and one that says nothing reads
// back unguided.
TEST(ProtocolTest, AFrameSaysWhetherItIsGuided) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  FrameAnnouncement guided_frame;
  guided_frame.frame = FrameIndex(3);
  guided_frame.products = {"beauty.exr"};
  guided_frame.guiding = FrameGuiding::kGuided;
  ASSERT_TRUE(Send(*pair.coordinator_node, guided_frame).has_value());
  FrameAnnouncement unguided_frame;
  unguided_frame.frame = FrameIndex(4);
  ASSERT_TRUE(Send(*pair.coordinator_node, unguided_frame).has_value());

  const auto guided = ReadFrame(Next(*pair.render_node, MessageKind::kFrame));
  ASSERT_TRUE(guided.has_value()) << guided.error().message();
  EXPECT_EQ(guided->guiding, FrameGuiding::kGuided);
  const auto unguided = ReadFrame(Next(*pair.render_node, MessageKind::kFrame));
  ASSERT_TRUE(unguided.has_value()) << unguided.error().message();
  EXPECT_EQ(unguided->guiding, FrameGuiding::kUnguided);
}

// A round to learn reads back with its frame, its round and its cameras'
// products. A round through no camera, through one product twice, or past
// the last round is malformed.
TEST(ProtocolTest, ARoundToLearnReadsBackAsSent) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const LearnRound sent{
      .frame = FrameIndex(5),
      .round = contract::pass::RoundIndex(1),
      .products = {ProductIndex(0), ProductIndex(2)},
      .images = contract::pass::ImageUse::kDisplay,
  };
  ASSERT_TRUE(Send(*pair.coordinator_node, sent).has_value());
  ASSERT_TRUE(Send(*pair.coordinator_node,
                   LearnRound{.frame = FrameIndex(5),
                              .round = contract::pass::RoundIndex(0),
                              .products = {}})
                  .has_value());
  ASSERT_TRUE(Send(*pair.coordinator_node,
                   LearnRound{.frame = FrameIndex(5),
                              .round = contract::pass::RoundIndex(0),
                              .products = {ProductIndex(1), ProductIndex(1)}})
                  .has_value());
  ASSERT_TRUE(Send(*pair.coordinator_node,
                   LearnRound{.frame = FrameIndex(5),
                              .round = contract::pass::RoundIndex(
                                  contract::pass::kLearningRounds.Value()),
                              .products = {ProductIndex(0)}})
                  .has_value());

  const auto round = ReadLearn(Next(*pair.render_node, MessageKind::kLearn));
  ASSERT_TRUE(round.has_value()) << round.error().message();
  EXPECT_EQ(round->frame, FrameIndex(5));
  EXPECT_EQ(round->round, contract::pass::RoundIndex(1));
  EXPECT_EQ(round->products, sent.products);
  EXPECT_EQ(round->images, contract::pass::ImageUse::kDisplay);
  EXPECT_FALSE(ReadLearn(Next(*pair.render_node, MessageKind::kLearn)));
  EXPECT_FALSE(ReadLearn(Next(*pair.render_node, MessageKind::kLearn)));
  EXPECT_FALSE(ReadLearn(Next(*pair.render_node, MessageKind::kLearn)));
}

// A field crosses in chunks that each fit a small message, and its assembly
// gives it back whole after the last one. A field of 3 MiB reads back byte for
// byte. An empty field for the render is one chunk, and says that the frame
// renders unguided.
TEST(ProtocolTest, AFieldCrossesInSmallChunksAndIsPutBackTogether) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  FieldMessage sent{
      .frame = FrameIndex(7), .use = FieldUse::kLearning, .bytes = {}};
  sent.bytes.resize(3U << 20U);
  for (std::size_t index = 0; index < sent.bytes.size(); ++index) {
    sent.bytes.at(index) = static_cast<std::byte>(index * 7U);
  }
  const std::vector<FieldChunk> chunks = ChunksOf(sent);
  ASSERT_EQ(chunks.size(), (3U << 20U) / kFieldChunkBytes);
  for (const FieldChunk& chunk : chunks) {
    ASSERT_TRUE(Send(*pair.coordinator_node, chunk).has_value());
  }
  const std::vector<FieldChunk> unguided = ChunksOf(FieldMessage{
      .frame = FrameIndex(7), .use = FieldUse::kRendering, .bytes = {}});
  ASSERT_EQ(unguided.size(), 1U);
  ASSERT_TRUE(Send(*pair.coordinator_node, unguided.front()).has_value());

  FieldAssembly assembly;
  std::optional<FieldMessage> field;
  for (std::size_t index = 0; index < chunks.size(); ++index) {
    EXPECT_FALSE(field.has_value());
    auto chunk = ReadField(Next(*pair.render_node, MessageKind::kField));
    ASSERT_TRUE(chunk.has_value()) << chunk.error().message();
    auto added = assembly.Add(*std::move(chunk));
    ASSERT_TRUE(added.has_value()) << added.error().message();
    field = *std::move(added);
  }
  ASSERT_TRUE(field.has_value());
  EXPECT_EQ(field->frame, FrameIndex(7));
  EXPECT_EQ(field->use, FieldUse::kLearning);
  EXPECT_EQ(field->bytes, sent.bytes);
  auto empty = ReadField(Next(*pair.render_node, MessageKind::kField));
  ASSERT_TRUE(empty.has_value()) << empty.error().message();
  const auto none = assembly.Add(*std::move(empty));
  ASSERT_TRUE(none.has_value() && none->has_value());
  EXPECT_EQ((*none)->use, FieldUse::kRendering);
  EXPECT_TRUE((*none)->bytes.empty());
}

// A field's assembly refuses an empty field for a round, and a chunk of
// another frame than the chunks before it.
TEST(ProtocolTest, AFieldsAssemblyRefusesWhatDoesNotMakeAField) {
  FieldAssembly assembly;
  EXPECT_FALSE(assembly
                   .Add({.frame = FrameIndex(1),
                         .use = FieldUse::kLearning,
                         .part = ChunkPart::kLast,
                         .bytes = {}})
                   .has_value());
  const auto first = assembly.Add({.frame = FrameIndex(1),
                                   .use = FieldUse::kRendering,
                                   .part = ChunkPart::kMore,
                                   .bytes = {std::byte{1}}});
  ASSERT_TRUE(first.has_value());
  EXPECT_FALSE(first->has_value());
  EXPECT_FALSE(assembly
                   .Add({.frame = FrameIndex(2),
                         .use = FieldUse::kRendering,
                         .part = ChunkPart::kLast,
                         .bytes = {std::byte{2}}})
                   .has_value());
}

// Light samples read back as sent, light from infinitely far among them.
// A chunk with a sample that breaks the rules of a light sample is
// malformed: here, one of negative light.
TEST(ProtocolTest, LightSamplesReadBackAsSent) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const contract::pass::LightSample near{
      .position = base::math::Pointf<base::math::World>(1.0F, 2.0F, 3.0F),
      .direction = base::math::Vectorf<base::math::World>(0.0F, 0.0F, 1.0F),
      .light = 0.75F,
      .density = 0.5F,
      .distance = base::quantity::Meters<float>(2.5F),
  };
  contract::pass::LightSample far = near;
  far.distance =
      base::quantity::Meters<float>(std::numeric_limits<float>::infinity());
  const SampleChunk sent{
      .frame = FrameIndex(1),
      .round = contract::pass::RoundIndex(1),
      .traced = PassCount(12),
      .part = ChunkPart::kLast,
      .samples = {near, far},
  };
  ASSERT_TRUE(Send(*pair.render_node, sent).has_value());
  contract::pass::LightSample negative = near;
  negative.light = -1.0F;
  ASSERT_TRUE(Send(*pair.render_node,
                   SampleChunk{.frame = FrameIndex(1),
                               .round = contract::pass::RoundIndex(0),
                               .traced = PassCount(1),
                               .part = ChunkPart::kMore,
                               .samples = {negative}})
                  .has_value());

  const auto chunk =
      ReadSamples(Next(*pair.coordinator_node, MessageKind::kSamples));
  ASSERT_TRUE(chunk.has_value()) << chunk.error().message();
  EXPECT_EQ(chunk->frame, FrameIndex(1));
  EXPECT_EQ(chunk->round, contract::pass::RoundIndex(1));
  EXPECT_EQ(chunk->traced, PassCount(12));
  EXPECT_EQ(chunk->part, ChunkPart::kLast);
  EXPECT_EQ(chunk->samples, sent.samples);
  EXPECT_FALSE(
      ReadSamples(Next(*pair.coordinator_node, MessageKind::kSamples)));
}

// A small image crosses in chunks that each fit a small message, and its
// assembly gives it back whole after the last one. An image of 1 MiB of
// floats reads back float for float. A chunk with a float that is not finite
// is malformed: no mean of a film is.
TEST(ProtocolTest, ASmallImageCrossesInSmallChunksAndIsPutBackTogether) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  SmallImageMessage sent{.frame = FrameIndex(3),
                         .round = contract::pass::RoundIndex(1),
                         .product = ProductIndex(2),
                         .pixels = {}};
  sent.pixels.resize(std::size_t{1} << 18U);
  for (std::size_t index = 0; index < sent.pixels.size(); ++index) {
    sent.pixels.at(index) = static_cast<float>(index % 1000) / 8.0F;
  }
  const std::vector<SmallImageChunk> chunks = ChunksOf(sent);
  ASSERT_EQ(chunks.size(), 4U);
  for (const SmallImageChunk& chunk : chunks) {
    ASSERT_TRUE(Send(*pair.render_node, chunk).has_value());
  }
  SmallImageChunk wrong = chunks.front();
  wrong.pixels.front() = std::numeric_limits<float>::infinity();
  ASSERT_TRUE(Send(*pair.render_node, wrong).has_value());

  SmallImageAssembly assembly;
  std::optional<SmallImageMessage> image;
  for (std::size_t index = 0; index < chunks.size(); ++index) {
    EXPECT_FALSE(image.has_value());
    auto chunk =
        ReadSmallImage(Next(*pair.coordinator_node, MessageKind::kSmallImage));
    ASSERT_TRUE(chunk.has_value()) << chunk.error().message();
    auto added = assembly.Add(*std::move(chunk));
    ASSERT_TRUE(added.has_value()) << added.error().message();
    image = *std::move(added);
  }
  ASSERT_TRUE(image.has_value());
  EXPECT_EQ(image->frame, FrameIndex(3));
  EXPECT_EQ(image->round, contract::pass::RoundIndex(1));
  EXPECT_EQ(image->product, ProductIndex(2));
  EXPECT_EQ(image->pixels, sent.pixels);
  EXPECT_FALSE(
      ReadSmallImage(Next(*pair.coordinator_node, MessageKind::kSmallImage)));
}

// A small image's assembly refuses a chunk of another product than the
// chunks before it.
TEST(ProtocolTest, ASmallImagesAssemblyRefusesAChunkOfAnotherImage) {
  SmallImageAssembly assembly;
  const auto first = assembly.Add({.frame = FrameIndex(1),
                                   .round = contract::pass::RoundIndex(0),
                                   .product = ProductIndex(0),
                                   .part = ChunkPart::kMore,
                                   .pixels = {1.0F}});
  ASSERT_TRUE(first.has_value());
  EXPECT_FALSE(first->has_value());
  EXPECT_FALSE(assembly
                   .Add({.frame = FrameIndex(1),
                         .round = contract::pass::RoundIndex(0),
                         .product = ProductIndex(1),
                         .part = ChunkPart::kLast,
                         .pixels = {2.0F}})
                   .has_value());
}

// A chunk of a small image as large as a chunk may be stays within a small
// message, with room for its head.
TEST(ProtocolTest, AFullChunkOfASmallImageIsASmallMessage) {
  const std::uint64_t head = 4 + 4 + 4 + 1 + 8;
  EXPECT_LE((kSmallImageChunkFloats * sizeof(float)) + head,
            transport::MaxPayload(MessageKind::kSmallImage).value_or(0));
}

// A chunk of samples as large as a chunk may be stays within a small
// message, with room for its head.
TEST(ProtocolTest, AFullChunkOfSamplesIsASmallMessage) {
  const std::uint64_t head = 4 + 4 + 8 + 1 + 8;
  EXPECT_LE(kSampleChunkBytes + head,
            transport::MaxPayload(MessageKind::kSamples).value_or(0));
}

// A film's request and its grant each carry their product frame. The render
// node says that the film of frame 4, product 2, is ready, and the coordinator
// node grants it. Both messages read back with that product frame.
TEST(ProtocolTest, AFilmIsGrantedForItsProductFrame) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const ProductFrame product = At(4, 2);
  ASSERT_TRUE(
      Send(*pair.render_node, FilmReady{.product = product}).has_value());
  const auto ready =
      ReadFilmReady(Next(*pair.coordinator_node, MessageKind::kFilmReady));
  ASSERT_TRUE(ready.has_value()) << ready.error().message();
  EXPECT_EQ(ready->product, product);

  ASSERT_TRUE(
      Send(*pair.coordinator_node, FilmGrant{.product = product}).has_value());
  const auto grant =
      ReadFilmGrant(Next(*pair.render_node, MessageKind::kFilmSend));
  ASSERT_TRUE(grant.has_value()) << grant.error().message();
  EXPECT_EQ(grant->product, product);
}

// A commit carries each device's fit and each product's view. One device
// fits the frame and one sits it out. The view's transforms and pixel
// aspect ratio read back as sent.
TEST(ProtocolTest, ACommitCarriesEachDevicesFitAndEachProductsView) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const auto world_to_camera =
      base::math::Transformd<base::math::World,
                             base::math::Camera>::Translation(0.0, 0.0, -4.0);
  // The translation, with its first row scaled by 2.5.
  const std::array<double, 16> numbers{
      2.5, 0.0, 0.0,  0.0,  //
      0.0, 1.0, 0.0,  0.0,  //
      0.0, 0.0, 1.0,  0.0,  //
      0.0, 0.0, -4.0, 1.0,
  };
  const auto world_to_ndc =
      base::math::Projectiond<base::math::World>::FromRows(numbers);
  const CommittedFrame sent{
      .frame = FrameIndex(2),
      .devices = {{.fit = DeviceFit::kFits,
                   .held_bytes = base::quantity::Bytes(4096),
                   .held_by_kind = {}},
                  {.fit = DeviceFit::kSatOut,
                   .held_bytes = base::quantity::Bytes(),
                   .held_by_kind = {}}},
      .views = {{.world_to_camera = world_to_camera,
                 .world_to_ndc = world_to_ndc,
                 .file_pixel_aspect_ratio = 1.25F}},
      .host_copies = {},
  };
  ASSERT_TRUE(Send(*pair.render_node, sent).has_value());

  const auto committed =
      ReadCommitted(Next(*pair.coordinator_node, MessageKind::kCommitted));
  ASSERT_TRUE(committed.has_value()) << committed.error().message();
  EXPECT_EQ(committed->frame, FrameIndex(2));
  ASSERT_EQ(committed->devices.size(), 2U);
  EXPECT_EQ(committed->devices.at(0).held_bytes, base::quantity::Bytes(4096));
  EXPECT_EQ(committed->devices.at(1).fit, DeviceFit::kSatOut);
  ASSERT_EQ(committed->views.size(), 1U);
  EXPECT_EQ(committed->views.at(0).world_to_camera, world_to_camera);
  EXPECT_EQ(committed->views.at(0).world_to_ndc, world_to_ndc);
  EXPECT_EQ(committed->views.at(0).file_pixel_aspect_ratio, 1.25F);
}

// A commit carries what a device that sat out held as it ran out of memory,
// by kind, and the bytes of the frame's changes by kind, so that the
// coordinator node can say what filled the memory. gpu1 held 3 MiB of textures
// and 1 MiB of points. The frame's host copies held 2 MiB of points and 512
// bytes of cameras.
TEST(ProtocolTest, ACommitCarriesWhatASatOutDeviceHeldAndTheFramesChanges) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  constexpr base::quantity::Bytes kMiB(std::uint64_t{1} << 20U);
  using enum contract::metric::MemoryKind;
  contract::metric::HeldByKind held;
  held.at(kTextures) = kMiB * 3U;
  held.at(kPoints) = kMiB;
  contract::metric::HeldByKind changes;
  changes.at(kPoints) = kMiB * 2U;
  changes.at(kCameras) = base::quantity::Bytes(512);
  const CommittedFrame sent{
      .frame = FrameIndex(4),
      .devices = {{.fit = DeviceFit::kSatOut,
                   .held_bytes = held.total(),
                   .held_by_kind = held}},
      .views = {},
      .host_copies = changes,
  };
  ASSERT_TRUE(Send(*pair.render_node, sent).has_value());

  const auto committed =
      ReadCommitted(Next(*pair.coordinator_node, MessageKind::kCommitted));
  ASSERT_TRUE(committed.has_value()) << committed.error().message();
  ASSERT_EQ(committed->devices.size(), 1U);
  EXPECT_EQ(committed->devices.at(0).fit, DeviceFit::kSatOut);
  EXPECT_EQ(committed->devices.at(0).held_bytes, kMiB * 4U);
  EXPECT_EQ(committed->devices.at(0).held_by_kind.bytes, held.bytes);
  EXPECT_EQ(committed->host_copies.bytes, changes.bytes);
}

// A heartbeat carries the passes finished of each product of its frame.
// The counts 12, 0 and 5 of frame 3 read back in order.
TEST(ProtocolTest, AHeartbeatCarriesThePassesFinishedOfEachProductFrame) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const std::vector<ImageTilePassTotal> finished{
      ImageTilePassTotal(12), ImageTilePassTotal(0), ImageTilePassTotal(5)};
  ASSERT_TRUE(Send(*pair.render_node, NodeHeartbeat{.frame = FrameIndex(3),
                                                    .finished = finished,
                                                    .devices = {},
                                                    .sampled_disk = {},
                                                    .sampled_network = {},
                                                    .compiling = {}})
                  .has_value());
  const auto beat =
      ReadHeartbeat(Next(*pair.coordinator_node, MessageKind::kHeartbeat));
  ASSERT_TRUE(beat.has_value()) << beat.error().message();
  EXPECT_EQ(beat->frame, FrameIndex(3));
  EXPECT_EQ(beat->finished, finished);
}

// A heartbeat carries each device's live figures, each figure present or
// absent. A device with every figure and one with none read back as sent.
TEST(ProtocolTest, AHeartbeatCarriesEachDevicesLiveFigures) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const base::machine::LiveFigures every{
      .waited = std::chrono::nanoseconds(1'500'000'001),
      .memory_used = base::quantity::Bytes(3'000'000'000),
      .memory_total = base::quantity::Bytes(24'000'000'000),
      .slowdown = base::machine::Slowdown::kPower,
      .busy = base::quantity::Fraction(0.88F),
      .throttled = base::quantity::Fraction(0.09F),
      .others = base::quantity::Fraction(0.15F),
  };
  const base::machine::LiveFigures none{};
  ASSERT_TRUE(
      Send(*pair.render_node, NodeHeartbeat{.frame = FrameIndex(1),
                                            .finished = {ImageTilePassTotal(4)},
                                            .devices = {every, none},
                                            .sampled_disk = {},
                                            .sampled_network = {},
                                            .compiling = {}})
          .has_value());
  const auto beat =
      ReadHeartbeat(Next(*pair.coordinator_node, MessageKind::kHeartbeat));
  ASSERT_TRUE(beat.has_value()) << beat.error().message();
  ASSERT_EQ(beat->devices.size(), 2U);
  EXPECT_EQ(beat->devices.at(0).waited, every.waited);
  EXPECT_EQ(beat->devices.at(0).memory_used, every.memory_used);
  EXPECT_EQ(beat->devices.at(0).memory_total, every.memory_total);
  EXPECT_EQ(beat->devices.at(0).slowdown, every.slowdown);
  EXPECT_EQ(beat->devices.at(0).busy, every.busy);
  EXPECT_EQ(beat->devices.at(0).throttled, every.throttled);
  EXPECT_EQ(beat->devices.at(0).others, every.others);
  EXPECT_EQ(beat->devices.at(1).waited, std::nullopt);
  EXPECT_EQ(beat->devices.at(1).memory_used, std::nullopt);
  EXPECT_EQ(beat->devices.at(1).memory_total, std::nullopt);
  EXPECT_EQ(beat->devices.at(1).slowdown, std::nullopt);
  EXPECT_EQ(beat->devices.at(1).busy, std::nullopt);
  EXPECT_EQ(beat->devices.at(1).throttled, std::nullopt);
  EXPECT_EQ(beat->devices.at(1).others, std::nullopt);
  EXPECT_EQ(beat->finished,
            (std::vector<ImageTilePassTotal>{ImageTilePassTotal(4)}));
}

// A heartbeat carries the render node's sampled waits on the disk and on
// the network mounts, each to the nanosecond, or absent without a sampler's
// source. A heartbeat of a render node not ready holds them alone, and how
// long its devices have compiled their programs, while they do.
TEST(ProtocolTest, AHeartbeatCarriesTheSampledWaitsPresentAndAbsent) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const NodeHeartbeat present{
      .frame = FrameIndex(0),
      .finished = {},
      .devices = {},
      .sampled_disk = std::chrono::nanoseconds(2'500'000'007),
      .sampled_network = std::chrono::nanoseconds(1),
      .compiling = NodeCompile{.devices = {"gpu0", "gpu1"},
                               .time = std::chrono::nanoseconds(1'250'000'009)},
  };
  const NodeHeartbeat absent{
      .frame = FrameIndex(2),
      .finished = {ImageTilePassTotal(3)},
      .devices = {base::machine::LiveFigures{}},
      .sampled_disk = std::nullopt,
      .sampled_network = std::nullopt,
      .compiling = std::nullopt,
  };
  ASSERT_TRUE(Send(*pair.render_node, present).has_value());
  ASSERT_TRUE(Send(*pair.render_node, absent).has_value());
  const auto first =
      ReadHeartbeat(Next(*pair.coordinator_node, MessageKind::kHeartbeat));
  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(first->sampled_disk, std::chrono::nanoseconds(2'500'000'007));
  EXPECT_EQ(first->sampled_network, std::chrono::nanoseconds(1));
  ASSERT_TRUE(first->compiling.has_value());
  EXPECT_EQ(first->compiling->devices,
            (std::vector<std::string>{"gpu0", "gpu1"}));
  EXPECT_EQ(first->compiling->time, std::chrono::nanoseconds(1'250'000'009));
  EXPECT_EQ(first->frame, FrameIndex(0));
  EXPECT_TRUE(first->finished.empty());
  EXPECT_TRUE(first->devices.empty());
  const auto second =
      ReadHeartbeat(Next(*pair.coordinator_node, MessageKind::kHeartbeat));
  ASSERT_TRUE(second.has_value()) << second.error().message();
  EXPECT_EQ(second->sampled_disk, std::nullopt);
  EXPECT_EQ(second->sampled_network, std::nullopt);
  EXPECT_EQ(second->compiling, std::nullopt);
  EXPECT_EQ(second->finished,
            (std::vector<ImageTilePassTotal>{ImageTilePassTotal(3)}));
  EXPECT_EQ(second->devices.size(), 1U);
}

// A share outside 0 to 1 is no share: a heartbeat that carries one is
// malformed. A Fraction holds no such share. So the test sends a share of
// 1, which the wire carries as a double, and writes 1.5 over it.
TEST(ProtocolTest, AHeartbeatWithAShareOutOfRangeIsMalformed) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  base::machine::LiveFigures figures{};
  figures.busy = base::quantity::Fraction(1.0F);
  ASSERT_TRUE(Send(*pair.render_node, NodeHeartbeat{.frame = FrameIndex(1),
                                                    .finished = {},
                                                    .devices = {figures},
                                                    .sampled_disk = {},
                                                    .sampled_network = {},
                                                    .compiling = {}})
                  .has_value());
  std::vector<std::byte> payload =
      Next(*pair.coordinator_node, MessageKind::kHeartbeat);
  ASSERT_TRUE(ReadHeartbeat(payload).has_value());
  const double whole = 1.0;
  const double beyond = 1.5;
  const auto share =
      std::ranges::find_end(payload, std::as_bytes(std::span(&whole, 1)));
  ASSERT_FALSE(share.empty());
  std::ranges::copy(std::as_bytes(std::span(&beyond, 1)), share.begin());

  EXPECT_FALSE(ReadHeartbeat(payload).has_value());
}

// A leave for a problem carries its cause, its reason and the error's message.
// A render node that fails to render frame 2 leaves with all three, and they
// read back.
TEST(ProtocolTest, ALeaveCarriesItsReasonAndTheError) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.render_node,
                   NodeBye{.cause = LeaveCause::kProblem,
                           .reason = "it failed to render frame 2",
                           .message = "gpu0: an illegal memory access",
                           .figures = {}})
                  .has_value());
  const auto left = ReadBye(Next(*pair.coordinator_node, MessageKind::kBye));
  ASSERT_TRUE(left.has_value()) << left.error().message();
  EXPECT_EQ(left->cause, LeaveCause::kProblem);
  EXPECT_EQ(left->reason, "it failed to render frame 2");
  EXPECT_EQ(left->message, "gpu0: an illegal memory access");
}

// Returns a render node's figures of frame 3. They hold a load, a sync, a
// commit and two devices, one of which sits the frame out. Every kind of
// field has a value of its own. So a field read in the place of another
// shows.
RenderNodeFigures SomeFigures() {
  RenderNodeFigures figures;
  figures.frame = FrameIndex(3);
  contract::metric::LoadStatistics load;
  load.time = std::chrono::duration<double>(1.5);
  load.layers = contract::metric::LayerCount(4);
  load.prims = contract::metric::PrimCount(1204);
  load.io.blocked = std::chrono::duration<double>(0.25);
  load.io.read_bytes = base::quantity::Bytes(4096);
  load.io.network_read_bytes = base::quantity::Bytes(1'288'490'188);
  load.io.network_written_bytes = base::quantity::Bytes(0);
  load.io.sampled_disk_blocked = std::chrono::duration<double>(1.25);
  load.io.sampled_network_blocked = std::chrono::duration<double>(0.0);
  figures.load = load;
  figures.compile = std::chrono::duration<double>(8.125);
  figures.sync.time = std::chrono::duration<double>(2.25);
  figures.sync.prims = contract::metric::PrimCount(1180);
  figures.sync.host_copies.cameras = base::quantity::Bytes(77);
  figures.sync.prim_types.at(2).prims = contract::metric::PrimCount(9);
  figures.sync.dicing.triangles = contract::metric::TriangleCount(18'400'000);
  figures.commit = std::chrono::duration<double>(0.5);
  DeviceFigures cpu{
      .name = "cpu0",
      .fit = contract::metric::CommitFit::kFits,
      .commit = {},
      .products = {{.passes = PassCount(12),
                    .batches = base::quantity::BatchCount(5),
                    .batch_time = std::chrono::duration<double>(0.5),
                    .time = std::chrono::duration<double>(3.0),
                    .waiting = std::chrono::duration<double>(0.125),
                    .dropped_samples = base::quantity::SampleTotal(37),
                    .rays = {.camera = contract::pass::RayCount(1'000),
                             .bounce = contract::pass::RayCount(2'500),
                             .shadow =
                                 contract::pass::RayCount(4'000'000'000'000)}},
                   {.passes = PassCount(4),
                    .batches = base::quantity::BatchCount(1),
                    .batch_time = std::chrono::duration<double>(1.0),
                    .time = std::chrono::duration<double>(1.0),
                    .waiting = {},
                    .dropped_samples = base::quantity::SampleTotal(0),
                    .rays = {}}},
      .waiting = std::chrono::duration<double>(0.375)};
  cpu.commit.held_bytes = base::quantity::Bytes(1'288'490'188);
  cpu.commit.held_by_kind.at(contract::metric::MemoryKind::kPoints) =
      base::quantity::Bytes(1'000'000'000);
  cpu.commit.held_by_kind.at(contract::metric::MemoryKind::kPaths) =
      base::quantity::Bytes(288'490'188);
  cpu.commit.tlas_time = std::chrono::duration<double>(0.004);
  figures.devices = {cpu,
                     DeviceFigures{.name = "gpu0",
                                   .fit = contract::metric::CommitFit::kSatOut,
                                   .commit = {},
                                   .products = {},
                                   .waiting = {}}};
  figures.film_wait = std::chrono::duration<double>(0.0625);
  figures.send_buffer_ceiling = base::quantity::Bytes(212'992);
  figures.time = std::chrono::duration<double>(9.5);
  figures.peak_rss_bytes = base::quantity::Bytes(10'522'669'875);
  figures.rss_bytes = base::quantity::Bytes(9'663'676'416);
  figures.uncounted_bytes = base::quantity::Bytes(2'147'483'648);
  figures.system.major_faults = base::machine::MajorFaultCount(1200);
  figures.system.memory_limit = 8U * base::quantity::kGiB;
  figures.system.cpu_limit = 2.5;
  figures.system.quota_periods = {
      .passed = base::machine::QuotaPeriodCount(95),
      .throttled = base::machine::QuotaPeriodCount(31)};
  figures.system.cpus = base::machine::CpuCount(32);
  figures.system.cpu_pressure = std::chrono::milliseconds(4500);
  figures.scene_file_system = {
      .kind = base::machine::FileSystemKind::kOtherMount, .type = "virtiofs"};
  return figures;
}

// Expects `read` to be SomeFigures().
void ExpectSomeFigures(const RenderNodeFigures& read) {
  const RenderNodeFigures sent = SomeFigures();
  EXPECT_EQ(read.frame, FrameIndex(3));
  ASSERT_TRUE(read.load.has_value());
  EXPECT_EQ(read.load->time, sent.load->time);
  EXPECT_EQ(read.load->prims.Value(), 1204U);
  EXPECT_EQ(read.load->io.blocked, sent.load->io.blocked);
  EXPECT_EQ(read.load->io.read_bytes, base::quantity::Bytes(4096));
  EXPECT_EQ(read.load->io.network_read_bytes,
            base::quantity::Bytes(1'288'490'188));
  EXPECT_EQ(read.load->io.network_written_bytes, base::quantity::Bytes());
  EXPECT_EQ(read.load->io.sampled_disk_blocked,
            sent.load->io.sampled_disk_blocked);
  EXPECT_EQ(read.load->io.sampled_network_blocked,
            sent.load->io.sampled_network_blocked);
  EXPECT_EQ(read.compile, sent.compile);
  EXPECT_EQ(read.sync.time, sent.sync.time);
  EXPECT_EQ(read.sync.prims.Value(), 1180U);
  EXPECT_EQ(read.sync.host_copies.cameras, base::quantity::Bytes(77));
  EXPECT_EQ(read.sync.prim_types.at(2).prims.Value(), 9U);
  EXPECT_EQ(read.sync.dicing.triangles.Value(), 18'400'000U);
  EXPECT_EQ(read.commit, sent.commit);
  ASSERT_EQ(read.devices.size(), 2U);
  const DeviceFigures& cpu = read.devices.at(0);
  EXPECT_EQ(cpu.name, "cpu0");
  EXPECT_EQ(cpu.fit, contract::metric::CommitFit::kFits);
  EXPECT_EQ(cpu.commit.held_bytes, base::quantity::Bytes(1'288'490'188));
  EXPECT_EQ(cpu.commit.held_by_kind.bytes,
            sent.devices.at(0).commit.held_by_kind.bytes);
  EXPECT_EQ(cpu.commit.tlas_time, sent.devices.at(0).commit.tlas_time);
  ASSERT_EQ(cpu.products.size(), 2U);
  EXPECT_EQ(cpu.products.at(0).passes, PassCount(12));
  EXPECT_EQ(cpu.products.at(0).batches.Value(), 5U);
  EXPECT_EQ(cpu.products.at(0).batch_time,
            sent.devices.at(0).products.at(0).batch_time);
  EXPECT_EQ(cpu.products.at(0).waiting,
            sent.devices.at(0).products.at(0).waiting);
  EXPECT_EQ(cpu.products.at(0).dropped_samples.Value(), 37U);
  EXPECT_EQ(cpu.products.at(0).rays, sent.devices.at(0).products.at(0).rays);
  EXPECT_EQ(cpu.products.at(1).rays, contract::pass::RayCounts{});
  EXPECT_EQ(cpu.products.at(1).time, sent.devices.at(0).products.at(1).time);
  EXPECT_EQ(cpu.waiting, sent.devices.at(0).waiting);
  EXPECT_EQ(read.devices.at(1).name, "gpu0");
  EXPECT_EQ(read.devices.at(1).fit, contract::metric::CommitFit::kSatOut);
  EXPECT_EQ(read.film_wait, sent.film_wait);
  EXPECT_EQ(read.send_buffer_ceiling, base::quantity::Bytes(212'992));
  EXPECT_EQ(read.time, sent.time);
  EXPECT_EQ(read.peak_rss_bytes, base::quantity::Bytes(10'522'669'875));
  EXPECT_EQ(read.rss_bytes, base::quantity::Bytes(9'663'676'416));
  EXPECT_EQ(read.uncounted_bytes, base::quantity::Bytes(2'147'483'648));
  EXPECT_EQ(read.system.major_faults.Value(), 1200U);
  EXPECT_FALSE(read.system.memory_stalled.has_value());
  EXPECT_EQ(read.system.memory_limit, 8U * base::quantity::kGiB);
  EXPECT_EQ(read.system.cpu_limit, 2.5);
  EXPECT_EQ(read.system.quota_periods, sent.system.quota_periods);
  EXPECT_EQ(read.system.cpus.Value(), 32U);
  EXPECT_EQ(read.system.cpu_pressure, sent.system.cpu_pressure);
  EXPECT_FALSE(read.system.cpu_usage.has_value());
  EXPECT_EQ(read.scene_file_system.kind,
            base::machine::FileSystemKind::kOtherMount);
  EXPECT_EQ(read.scene_file_system.type, "virtiofs");
}

// A render node's figures read back as sent. Every field of
// SomeFigures() arrives with its value.
TEST(ProtocolTest, FiguresReadBackAsSent) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.render_node, SomeFigures()).has_value());
  const auto figures =
      ReadFigures(Next(*pair.coordinator_node, MessageKind::kFigures));
  ASSERT_TRUE(figures.has_value()) << figures.error().message();
  ExpectSomeFigures(*figures);
}

// A clean leave carries the figures of the frame it leaves. A render node
// that the coordinator node asks to stop leaves with SomeFigures(), and they
// read back.
TEST(ProtocolTest, ACleanLeaveCarriesItsFigures) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.render_node,
                   NodeBye{.cause = LeaveCause::kAsked,
                           .reason = "the coordinator node asked it to stop",
                           .message = {},
                           .figures = SomeFigures()})
                  .has_value());
  const auto left = ReadBye(Next(*pair.coordinator_node, MessageKind::kBye));
  ASSERT_TRUE(left.has_value()) << left.error().message();
  EXPECT_EQ(left->cause, LeaveCause::kAsked);
  ASSERT_TRUE(left->figures.has_value());
  ExpectSomeFigures(*left->figures);
}

// A time of a whole count of nanoseconds, as the figures hold a time.
contract::metric::PhaseTime Nanoseconds(std::int64_t count) {
  return std::chrono::nanoseconds(count);
}

// Returns a render node's figures whose every duration has a value of its
// own. The durations are `first` nanoseconds, then a `step` more each, in
// the order the figures declare them.
RenderNodeFigures FiguresOfDurations(std::int64_t first, std::int64_t step) {
  std::int64_t count = first - step;
  const auto next = [&count, step] {
    count += step;
    return Nanoseconds(count);
  };
  RenderNodeFigures figures;
  contract::metric::LoadStatistics load;
  load.time = next();
  load.io.blocked = next();
  load.io.sampled_disk_blocked = next();
  load.io.sampled_network_blocked = next();
  figures.load = load;
  figures.compile = next();
  figures.sync.time = next();
  for (contract::metric::PrimSyncStatistics& type : figures.sync.prim_types) {
    type.work = next();
  }
  figures.sync.dicing.work = next();
  figures.sync.dicing.wall = next();
  figures.sync.dicing.cpu = next();
  figures.commit = next();
  DeviceFigures device{
      .name = "cpu0",
      .fit = contract::metric::CommitFit::kFits,
      .commit = {},
      .products = {{.passes = PassCount(1),
                    .batches = base::quantity::BatchCount(1),
                    .batch_time = next(),
                    .time = next(),
                    .waiting = next(),
                    .dropped_samples = base::quantity::SampleTotal(0),
                    .rays = {}}},
      .waiting = next()};
  device.commit.copy_time = next();
  device.commit.structures_time = next();
  device.commit.tlas_time = next();
  figures.devices = {device};
  figures.film_wait = next();
  figures.time = next();
  figures.system.memory_stalled = next();
  figures.system.throttled = next();
  figures.system.cpu_pressure = next();
  figures.system.cpu_usage = next();
  return figures;
}

// The durations of `figures`, in the order FiguresOfDurations sets them.
std::vector<std::optional<contract::metric::PhaseTime>> DurationsOf(
    const RenderNodeFigures& figures) {
  std::vector<std::optional<contract::metric::PhaseTime>> durations;
  if (figures.load.has_value()) {
    durations.emplace_back(figures.load->time);
    durations.push_back(figures.load->io.blocked);
    durations.push_back(figures.load->io.sampled_disk_blocked);
    durations.push_back(figures.load->io.sampled_network_blocked);
  }
  durations.push_back(figures.compile);
  durations.emplace_back(figures.sync.time);
  for (const contract::metric::PrimSyncStatistics& type :
       figures.sync.prim_types) {
    durations.emplace_back(type.work);
  }
  durations.emplace_back(figures.sync.dicing.work);
  durations.emplace_back(figures.sync.dicing.wall);
  durations.emplace_back(figures.sync.dicing.cpu);
  durations.emplace_back(figures.commit);
  for (const DeviceFigures& device : figures.devices) {
    for (const DeviceProductFigures& product : device.products) {
      durations.emplace_back(product.batch_time);
      durations.emplace_back(product.time);
      durations.emplace_back(product.waiting);
    }
    durations.emplace_back(device.waiting);
    durations.emplace_back(device.commit.copy_time);
    durations.emplace_back(device.commit.structures_time);
    durations.emplace_back(device.commit.tlas_time);
  }
  durations.emplace_back(figures.film_wait);
  durations.emplace_back(figures.time);
  durations.push_back(figures.system.memory_stalled);
  durations.emplace_back(figures.system.throttled);
  durations.push_back(figures.system.cpu_pressure);
  durations.push_back(figures.system.cpu_usage);
  return durations;
}

// Every duration of a render node's figures reads back to the nanosecond.
// Each of them is sent as a second and its own count of nanoseconds, from 1
// on, and reads back as that count. No double holds such a time exactly, so
// only a field that crosses as its nanoseconds reads back with its count.
TEST(ProtocolTest, EveryDurationOfTheFiguresReadsBackToTheNanosecond) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.render_node, FiguresOfDurations(1'000'000'001, 1))
                  .has_value());
  const auto figures =
      ReadFigures(Next(*pair.coordinator_node, MessageKind::kFigures));
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  const auto durations = DurationsOf(*figures);
  // The figures hold 23 durations beside one per prim type.
  ASSERT_EQ(durations.size(), 23U + contract::metric::kPrimTypes);
  for (std::size_t index = 0; index < durations.size(); ++index) {
    ASSERT_TRUE(durations.at(index).has_value()) << index;
    EXPECT_EQ(
        std::chrono::round<std::chrono::nanoseconds>(*durations.at(index)),
        std::chrono::nanoseconds(1'000'000'001 +
                                 static_cast<std::int64_t>(index)))
        << index;
  }
}

// Figures read from the wire are sent again as the same bytes, even with
// durations so long that rounding could change them. A double of seconds near
// 50 days holds a time only to about 1 ns. The durations here are
// 4 315 422 224 325 012 ns, then 217 ns more each. If the writer took the
// nanosecond nearest each double, every one of these counts would come out 1 ns
// larger (NanosecondsOf, src/network/protocol/wire.h).
TEST(ProtocolTest, FiguresReadFromTheWireAreSentAsTheSameBytes) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.render_node, FiguresOfDurations(4'315'422'224'325'012, 217))
          .has_value());
  const std::vector<std::byte> first =
      Next(*pair.coordinator_node, MessageKind::kFigures);
  const auto figures = ReadFigures(first);
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  ASSERT_TRUE(Send(*pair.render_node, *figures).has_value());
  const std::vector<std::byte> second =
      Next(*pair.coordinator_node, MessageKind::kFigures);
  EXPECT_EQ(second, first);
  const auto again = ReadFigures(second);
  ASSERT_TRUE(again.has_value()) << again.error().message();
  ASSERT_TRUE(Send(*pair.render_node, *again).has_value());
  EXPECT_EQ(Next(*pair.coordinator_node, MessageKind::kFigures), first);
}

// Figures whose duration would not cross again as its own count are
// refused. The figures' time is sent as 2⁶² + 1024 ns, then its count is
// changed to 2⁶² + 997 ns. That count reads as the same double, which
// would cross again as 2⁶² + 1024 ns. So the figures do not read.
TEST(ProtocolTest, FiguresWhoseDurationWouldNotCrossAgainAreRefused) {
  constexpr std::int64_t kSent = (std::int64_t{1} << 62) + 1024;
  RenderNodeFigures sent;
  sent.time = std::chrono::nanoseconds(kSent);
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.render_node, sent).has_value());
  std::vector<std::byte> bytes =
      Next(*pair.coordinator_node, MessageKind::kFigures);
  ASSERT_TRUE(ReadFigures(bytes).has_value());

  const auto count = std::bit_cast<std::array<std::byte, 8>>(kSent);
  const auto found = std::ranges::search(bytes, count);
  ASSERT_FALSE(found.empty());
  ASSERT_TRUE(
      std::ranges::search(found.end(), bytes.end(), count.begin(), count.end())
          .empty())
      << "the count appears once";
  const auto changed = std::bit_cast<std::array<std::byte, 8>>(kSent - 27);
  std::ranges::copy(changed, found.begin());
  const auto figures = ReadFigures(bytes);
  ASSERT_FALSE(figures.has_value());
  EXPECT_EQ(figures.error().code(), base::core::ErrorCode::kInvalidArgument);
}

// A duration crosses as a whole count of nanoseconds. A time finer than a
// nanosecond reads back as the nearest one: 0.4 ns over a second is a
// second, and 0.4 ns under it too.
TEST(ProtocolTest, ADurationRoundsToTheNearestNanosecond) {
  RenderNodeFigures sent;
  sent.time = contract::metric::PhaseTime(1.0000000004);
  sent.film_wait = contract::metric::PhaseTime(0.9999999996);
  sent.system.cpu_usage = contract::metric::PhaseTime(1.0000000004);
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.render_node, sent).has_value());
  const auto figures =
      ReadFigures(Next(*pair.coordinator_node, MessageKind::kFigures));
  ASSERT_TRUE(figures.has_value()) << figures.error().message();

  EXPECT_EQ(figures->time, std::chrono::seconds(1));
  EXPECT_EQ(figures->film_wait, std::chrono::seconds(1));
  EXPECT_EQ(figures->system.cpu_usage, std::chrono::seconds(1));
}

// Figures cut short are refused. A payload of figures one byte short
// does not read.
TEST(ProtocolTest, FiguresCutShortAreRefused) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.render_node, SomeFigures()).has_value());
  const std::vector<std::byte> payload =
      Next(*pair.coordinator_node, MessageKind::kFigures);
  EXPECT_FALSE(
      ReadFigures(std::span(payload).first(payload.size() - 1)).has_value());
}

// A partial film arrives as its planes in order, however its chunks cut
// them. The film holds a count plane, a color plane and a depth plane, and
// its zones are the whole image: one row of pixels, cut into nine image
// tiles. The floats of every chunk, in order, are the three planes, and
// every chunk ends on a pixel.
TEST(ProtocolTest, AFilmArrivesAsItsPlanesInOrderAcrossChunks) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  // The count plane comes first, then two planes. The color plane is
  // longer than a chunk, so a chunk carries the end of one plane and the
  // start of the next. The counts leave the first chunk room for part of a
  // color pixel. The first chunk must not carry that part.
  constexpr std::size_t kPixels = (kFilmChunkBytes / 16) + 3;
  // Nine image tiles in a row: eight of 2048 pixels, and one of 3.
  const contract::film::FilmImageTiles tiles(
      {.first = {0, 0}, .end = {static_cast<std::int32_t>(kPixels), 1}},
      {2048, 1}, contract::product::ImageTileOrder::kScanline);
  ASSERT_EQ(tiles.size(), base::quantity::ImageTileCount(9));
  std::vector<float> counts(kPixels);
  std::vector<float> color(kPixels * 4);
  std::vector<float> depth(kPixels);
  for (std::size_t index = 0; index < counts.size(); ++index) {
    counts.at(index) = static_cast<float>(index % 7);
  }
  for (std::size_t index = 0; index < color.size(); ++index) {
    color.at(index) = static_cast<float>(index);
  }
  for (std::size_t index = 0; index < depth.size(); ++index) {
    depth.at(index) = -static_cast<float>(index + 1);
  }
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kColor,
       .pixels = color,
       .channels = base::quantity::ChannelCount(4)},
      {.source = contract::product::VarSource::kDepth,
       .pixels = depth,
       .channels = base::quantity::ChannelCount(1)},
  };
  contract::film::ZonePasses passes(ZoneOf(0, 4), PassCount(3));
  passes.Add(ZoneOf(4, 9), PassCount(1));
  const ProductFrame product = At(3, 1);
  ASSERT_TRUE(SendFilm(*pair.render_node, product, passes, tiles,
                       {.counts = counts, .vars = planes})
                  .has_value());

  const auto head =
      ReadFilmHead(Next(*pair.coordinator_node, MessageKind::kFilmHeader));
  ASSERT_TRUE(head.has_value()) << head.error().message();
  EXPECT_EQ(head->product, product);
  EXPECT_EQ(head->passes, passes);
  EXPECT_EQ(head->floats, contract::film::FilmFloatCount(
                              counts.size() + color.size() + depth.size()));
  std::vector<float> arrived;
  while (arrived.size() < head->floats.Value()) {
    const std::vector<std::byte> payload =
        Next(*pair.coordinator_node, MessageKind::kFilmChunk);
    const auto chunk = ReadFilmChunk(payload);
    ASSERT_TRUE(chunk.has_value()) << chunk.error().message();
    EXPECT_EQ(chunk->product, product);
    EXPECT_LE(chunk->bytes.size(), kFilmChunkBytes);
    std::vector<float> floats(chunk->bytes.size() / sizeof(float));
    std::ranges::copy(chunk->bytes,
                      std::as_writable_bytes(std::span(floats)).begin());
    arrived.insert(arrived.end(), floats.begin(), floats.end());
    // Every chunk ends on a pixel. Within the color plane, a chunk ends on
    // a multiple of its 4 channels.
    const std::size_t end = arrived.size();
    if (end > counts.size() && end < counts.size() + color.size()) {
      EXPECT_EQ((end - counts.size()) % 4, 0U) << "a chunk ends at " << end;
    }
  }
  std::vector<float> expected = counts;
  expected.insert(expected.end(), color.begin(), color.end());
  expected.insert(expected.end(), depth.begin(), depth.end());
  EXPECT_EQ(arrived, expected);
}

// A partial film carries the pixels of the image tiles of its zones, and no
// other. The image is 6 × 4 pixels, cut into image tiles of 2 × 2 in
// scanline order:
//
//   pixels                      image tiles
//    0  1 │ 2  3 │ 4  5           0 │ 1 │ 2
//    6  7 │ 8  9 │10 11
//   ──────┼──────┼──────         ───┼───┼───
//   12 13 │14 15 │16 17           3 │ 4 │ 5
//   18 19 │20 21 │22 23
//
// The film holds the zones [1, 2) and [4, 6). Its header counts the floats
// of their 12 pixels. Its chunks carry the counts of those pixels, zone by
// zone and image tile by image tile, then their colors in the same order.
TEST(ProtocolTest, AFilmCarriesOnlyThePixelsOfItsZones) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  const contract::film::FilmImageTiles tiles(
      {.first = {0, 0}, .end = {6, 4}}, {2, 2},
      contract::product::ImageTileOrder::kScanline);
  // A pixel's count is its index, and its color is 100 + its index, then
  // the negative of that.
  std::vector<float> counts(24);
  std::vector<float> color(24 * 2);
  for (std::size_t pixel = 0; pixel < counts.size(); ++pixel) {
    counts.at(pixel) = static_cast<float>(pixel);
    color.at(pixel * 2) = 100.0F + static_cast<float>(pixel);
    color.at((pixel * 2) + 1) = -100.0F - static_cast<float>(pixel);
  }
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kColor,
       .pixels = color,
       .channels = base::quantity::ChannelCount(2)}};
  contract::film::ZonePasses passes(ZoneOf(1, 2), PassCount(2));
  passes.Add(ZoneOf(4, 6), PassCount(5));
  ASSERT_TRUE(SendFilm(*pair.render_node, At(0, 0), passes, tiles,
                       {.counts = counts, .vars = planes})
                  .has_value());

  const auto head =
      ReadFilmHead(Next(*pair.coordinator_node, MessageKind::kFilmHeader));
  ASSERT_TRUE(head.has_value()) << head.error().message();
  EXPECT_EQ(head->passes, passes);
  EXPECT_EQ(head->floats, contract::film::FilmFloatCount(12 * 3));
  const std::vector<std::byte> payload =
      Next(*pair.coordinator_node, MessageKind::kFilmChunk);
  const auto chunk = ReadFilmChunk(payload);
  ASSERT_TRUE(chunk.has_value()) << chunk.error().message();
  std::vector<float> arrived(chunk->bytes.size() / sizeof(float));
  std::ranges::copy(chunk->bytes,
                    std::as_writable_bytes(std::span(arrived)).begin());

  const std::vector<std::size_t> pixels = {2,  3,  8,  9,  14, 15,
                                           20, 21, 16, 17, 22, 23};
  std::vector<float> expected;
  for (const std::size_t pixel : pixels) {
    expected.push_back(static_cast<float>(pixel));
  }
  for (const std::size_t pixel : pixels) {
    expected.push_back(100.0F + static_cast<float>(pixel));
    expected.push_back(-100.0F - static_cast<float>(pixel));
  }
  EXPECT_EQ(arrived, expected);
}

// A film of some zones, sent as its header and its chunk, folds into the
// pixels of those zones, and into no other. The image is the one of the test
// above: 6 × 4 pixels in image tiles of 2 × 2, numbered row after row, and the
// film holds the zones [1, 2) and [4, 6). Each pixel that the render node
// rendered arrives in the product film with its count and its color. Every
// other pixel stays at zero.
TEST(ProtocolTest, AFilmOfSomeZonesFoldsIntoThePixelsOfItsZones) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  constexpr std::size_t kPixels = 24;
  constexpr base::identity::RenderNodeId kSender{1};
  const contract::film::FilmImageTiles tiles(
      {.first = {0, 0}, .end = {6, 4}}, {2, 2},
      contract::product::ImageTileOrder::kScanline);
  // A pixel's count is 1 to 3, and its color is 100 + its index, then the
  // negative of that.
  std::vector<float> counts(kPixels);
  std::vector<float> color(kPixels * 2);
  for (std::size_t pixel = 0; pixel < kPixels; ++pixel) {
    counts.at(pixel) = static_cast<float>(1 + (pixel % 3));
    color.at(pixel * 2) = 100.0F + static_cast<float>(pixel);
    color.at((pixel * 2) + 1) = -100.0F - static_cast<float>(pixel);
  }
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kColor,
       .pixels = color,
       .channels = base::quantity::ChannelCount(2)}};
  contract::film::ZonePasses passes(ZoneOf(1, 2), PassCount(3));
  passes.Add(ZoneOf(4, 6), PassCount(3));
  ASSERT_TRUE(SendFilm(*pair.render_node, At(0, 0), passes, tiles,
                       {.counts = counts, .vars = planes})
                  .has_value());

  // The product film of that image: the count plane, then the color.
  contract::film::FilmLayout layout;
  layout.storage.at(0) = {
      .offset = contract::film::FilmFloatIndex(kPixels),
      .channels = base::quantity::ChannelCount(2),
      .source = contract::product::VarSource::kColor,
  };
  layout.count = contract::film::PlaneCount(1);
  layout.pixels = base::quantity::PixelCount(kPixels);
  layout.floats = contract::film::FilmFloatCount(kPixels * 3);
  auto product_film = contract::film::ProductFilm::Reserve(layout.floats);
  ASSERT_TRUE(product_film.has_value()) << product_film.error().message();
  ASSERT_TRUE(product_film->Start(layout, tiles).has_value());
  ASSERT_EQ(product_film->Ready(kSender),
            contract::film::ProductFilm::Answer::kSend);

  const auto head =
      ReadFilmHead(Next(*pair.coordinator_node, MessageKind::kFilmHeader));
  ASSERT_TRUE(head.has_value()) << head.error().message();
  ASSERT_TRUE(
      product_film->Begin(kSender, head->passes, head->floats).has_value());
  const std::vector<std::byte> payload =
      Next(*pair.coordinator_node, MessageKind::kFilmChunk);
  const auto chunk = ReadFilmChunk(payload);
  ASSERT_TRUE(chunk.has_value()) << chunk.error().message();
  const auto whole = product_film->Fold(kSender, chunk->bytes);
  ASSERT_TRUE(whole.has_value()) << whole.error().message();
  EXPECT_TRUE(*whole);

  // The pixels of the image tiles 1, 4 and 5.
  const std::vector<std::size_t> rendered = {2,  3,  8,  9,  14, 15,
                                             16, 17, 20, 21, 22, 23};
  std::vector<float> expected(kPixels * 3, 0.0F);
  for (const std::size_t pixel : rendered) {
    expected.at(pixel) = counts.at(pixel);
    expected.at(kPixels + (pixel * 2)) = color.at(pixel * 2);
    expected.at(kPixels + (pixel * 2) + 1) = color.at((pixel * 2) + 1);
  }
  const std::span<const float> film = product_film->film();
  EXPECT_EQ(std::vector<float>(film.begin(), film.end()), expected);
}

// A pixel larger than a chunk goes alone in a chunk of its own. The film
// has one var of two pixels, each of one float more than a chunk holds.
// The counts go in one chunk, then each pixel in one chunk.
TEST(ProtocolTest, APixelLargerThanAChunkGoesAloneInOne) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  // One var of two pixels, each of more floats than a chunk holds. Each
  // pixel is an image tile.
  constexpr std::uint32_t kChannels = (kFilmChunkBytes / sizeof(float)) + 1;
  const contract::film::FilmImageTiles tiles(
      {.first = {0, 0}, .end = {2, 1}}, {1, 1},
      contract::product::ImageTileOrder::kScanline);
  std::vector<float> counts(2, 1.0F);
  std::vector<float> wide(2 * std::size_t{kChannels}, 0.5F);
  const std::vector<contract::product::FilmVar> planes{
      {.source = contract::product::VarSource::kColor,
       .pixels = wide,
       .channels = base::quantity::ChannelCount(kChannels)}};
  ASSERT_TRUE(SendFilm(*pair.render_node, At(0, 0),
                       contract::film::ZonePasses(ZoneOf(0, 2), PassCount(1)),
                       tiles, {.counts = counts, .vars = planes})
                  .has_value());
  ASSERT_TRUE(
      ReadFilmHead(Next(*pair.coordinator_node, MessageKind::kFilmHeader))
          .has_value());
  // The counts go first, then each pixel in a chunk of its own.
  for (const std::size_t floats :
       {std::size_t{2}, std::size_t{kChannels}, std::size_t{kChannels}}) {
    const std::vector<std::byte> payload =
        Next(*pair.coordinator_node, MessageKind::kFilmChunk);
    const auto chunk = ReadFilmChunk(payload);
    ASSERT_TRUE(chunk.has_value());
    EXPECT_EQ(chunk->bytes.size(), floats * sizeof(float));
  }
}

// A zone carries the film interval T that the coordinator node sized it by.
// The render node schedules its partial films by that T. A zone with
// T = 12.5 s reads back with its product frame, its passes and its T.
TEST(ProtocolTest, AHandedZoneReadsBackWithItsFilmInterval) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.coordinator_node,
           HandedZone{.product = At(3, 1),
                      .passes = Passes(4, 6),
                      .film_interval = std::chrono::milliseconds(12500)})
          .has_value());
  const auto taken =
      ReadHandedZone(Next(*pair.render_node, MessageKind::kZone));
  ASSERT_TRUE(taken.has_value()) << taken.error().message();
  EXPECT_EQ(taken->product, At(3, 1));
  EXPECT_EQ(taken->passes.first, PassIndex(4));
  EXPECT_EQ(taken->passes.end, PassIndex(6));
  EXPECT_EQ(taken->film_interval, std::chrono::duration<double>(12.5));
}

// A zone's T crosses as its nanoseconds, in 64 bits, the last field of
// the zone. A T of 1.000000001 s is 1 000 000 001 on the wire, and reads
// back to the nanosecond. A zone with a T of zero or below does not read.
TEST(ProtocolTest, ABlocksFilmIntervalCrossesAsItsNanoseconds) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.coordinator_node,
           HandedZone{.product = At(3, 1),
                      .passes = Passes(4, 6),
                      .film_interval = std::chrono::nanoseconds(1'000'000'001)})
          .has_value());
  const std::vector<std::byte> payload =
      Next(*pair.render_node, MessageKind::kZone);
  ASSERT_GE(payload.size(), sizeof(std::int64_t));
  std::array<std::byte, sizeof(std::int64_t)> last{};
  std::ranges::copy(std::span(payload).last(last.size()), last.begin());
  const auto on_the_wire = std::bit_cast<std::int64_t>(last);
  EXPECT_EQ(on_the_wire, 1'000'000'001);
  const auto taken = ReadHandedZone(payload);
  ASSERT_TRUE(taken.has_value()) << taken.error().message();
  EXPECT_EQ(taken->film_interval, std::chrono::nanoseconds(1'000'000'001));

  for (const std::chrono::nanoseconds interval :
       {std::chrono::nanoseconds(0), std::chrono::nanoseconds(-1),
        std::chrono::nanoseconds::min()}) {
    ASSERT_TRUE(
        Send(*pair.coordinator_node, HandedZone{.product = At(0, 0),
                                                .passes = Passes(0, 1),
                                                .film_interval = interval})
            .has_value());
    const auto refused =
        ReadHandedZone(Next(*pair.render_node, MessageKind::kZone));
    ASSERT_FALSE(refused.has_value()) << interval.count();
    EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kInvalidArgument);
  }
}

// A zone's payload is 32 bytes: its frame, its product, its zone's first
// image tile and the image tile after its last, its first pass and the pass
// after its last, each a little-endian 32-bit number. Then comes its film
// interval as nanoseconds, a little-endian signed 64-bit count. Every byte of
// the six numbers differs, so a field out of place or of another width shows.
// 12.5 s is 12 500 000 000 ns, 0x00000002e90edd00.
TEST(ProtocolTest, AHandedZoneCrossesAsSixNumbersAndItsFilmInterval) {
  const std::vector<std::byte> bytes = BytesOf({
      0x01, 0x02, 0x03, 0x04,  // The frame, 0x04030201.
      0x05, 0x06, 0x07, 0x08,  // The product, 0x08070605.
      0x11, 0x12, 0x13, 0x14,  // The first image tile, 0x14131211.
      0x15, 0x16, 0x17, 0x18,  // The image tile after the last, 0x18171615.
      0x09, 0x0a, 0x0b, 0x0c,  // The first pass, 0x0c0b0a09.
      0x0d, 0x0e, 0x0f, 0x10,  // The pass after the last, 0x100f0e0d.
      0x00, 0xdd, 0x0e, 0xe9, 0x02, 0x00, 0x00, 0x00,  // 12.5 s.
  });
  const HandedZone sent{
      .product = At(0x04030201, 0x08070605),
      .zone = {.first = base::quantity::ImageTileIndex(0x14131211),
               .end = base::quantity::ImageTileIndex(0x18171615)},
      .passes = Passes(0x0c0b0a09, 0x100f0e0d),
      .film_interval = std::chrono::milliseconds(12500)};
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.coordinator_node, sent).has_value());
  EXPECT_EQ(Next(*pair.render_node, MessageKind::kZone), bytes);

  const auto taken = ReadHandedZone(bytes);
  ASSERT_TRUE(taken.has_value()) << taken.error().message();
  EXPECT_EQ(taken->product, sent.product);
  EXPECT_EQ(taken->zone, sent.zone);
  EXPECT_EQ(taken->passes.first, sent.passes.first);
  EXPECT_EQ(taken->passes.end, sent.passes.end);
  EXPECT_EQ(taken->film_interval, sent.film_interval);
}

// A handed zone ends at or after its first image tile. One that ends before it
// does not read.
TEST(ProtocolTest, AHandedZoneWhoseZoneEndsBeforeItStartsDoesNotRead) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(
      Send(*pair.coordinator_node,
           HandedZone{.product = At(0, 0),
                      .zone = {.first = base::quantity::ImageTileIndex(8),
                               .end = base::quantity::ImageTileIndex(4)},
                      .passes = Passes(0, 1),
                      .film_interval = std::chrono::seconds(1)})
          .has_value());
  const auto refused =
      ReadHandedZone(Next(*pair.render_node, MessageKind::kZone));
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code(), base::core::ErrorCode::kInvalidArgument);
}

// A zone keeps its T to the nanosecond, however long. A T of 2⁶³ − 17 ns
// lies where a double of seconds rounds up to 2⁶³ ns, past the largest
// count. The zone reads, and sent again it crosses as the same bytes.
TEST(ProtocolTest, AHandedZoneOfTheLongestFilmIntervalIsSentAsItWasRead) {
  const std::vector<std::byte> bytes = BytesOf({
      0x07, 0x00, 0x00, 0x00,                          // Frame 7.
      0x00, 0x00, 0x00, 0x00,                          // Product 0.
      0x00, 0x00, 0x00, 0x00,                          // No image tile,
      0x00, 0x00, 0x00, 0x00,                          // from 0 to 0.
      0x00, 0x00, 0x00, 0x00,                          // No pass, from 0
      0x00, 0x00, 0x00, 0x00,                          // to 0.
      0xef, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f,  // 2⁶³ − 17 ns.
  });
  const auto taken = ReadHandedZone(bytes);
  ASSERT_TRUE(taken.has_value()) << taken.error().message();

  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.coordinator_node, *taken).has_value());
  const std::vector<std::byte> sent =
      Next(*pair.render_node, MessageKind::kZone);
  EXPECT_EQ(sent, bytes);
  const auto again = ReadHandedZone(sent);
  ASSERT_TRUE(again.has_value()) << again.error().message();
  EXPECT_EQ(again->film_interval, taken->film_interval);
}

// A heartbeat's payload is its frame, a little-endian 32-bit number, then
// two arrays. Each array is a 64-bit count, then its elements. The passes
// finished of each product are 64-bit counts of passes of image tiles. The
// sampled waits on the disk and on the network mounts follow:
// each a byte, 1 when present, then its nanoseconds in 64 bits. This
// heartbeat has two products, no device, and a sampled wait on the disk
// alone.
TEST(ProtocolTest, AHeartbeatCrossesWithItsPassesAs64BitCounts) {
  const std::vector<std::byte> bytes = BytesOf({
      0x01, 0x02, 0x03, 0x04,                          // The frame.
      0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // Two products.
      0x05, 0x06, 0x07, 0x08, 0x00, 0x00, 0x00, 0x00,  // 0x08070605 passes.
      0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // 12 passes.
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // No device.
      0x01,                                            // A wait on the disk:
      0x09, 0x0a, 0x0b, 0x0c, 0x00, 0x00, 0x00, 0x00,  // 0x0c0b0a09 ns.
      0x00,                                            // None on the network.
      0x00,                                            // No compile.
  });
  const NodeHeartbeat sent{
      .frame = FrameIndex(0x04030201),
      .finished = {ImageTilePassTotal(0x08070605), ImageTilePassTotal(12)},
      .devices = {},
      .sampled_disk = std::chrono::nanoseconds(0x0c0b0a09),
      .sampled_network = std::nullopt,
      .compiling = std::nullopt};
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.render_node, sent).has_value());
  EXPECT_EQ(Next(*pair.coordinator_node, MessageKind::kHeartbeat), bytes);

  const auto beat = ReadHeartbeat(bytes);
  ASSERT_TRUE(beat.has_value()) << beat.error().message();
  EXPECT_EQ(beat->frame, sent.frame);
  EXPECT_EQ(beat->finished, sent.finished);
  EXPECT_TRUE(beat->devices.empty());
  EXPECT_EQ(beat->sampled_disk, sent.sampled_disk);
  EXPECT_EQ(beat->sampled_network, std::nullopt);
}

// A heartbeat counts the passes of image tiles finished in 64 bits: an image of
// many image tiles takes past 32 bits at a few passes. 2³² + 12 read back.
TEST(ProtocolTest, AHeartbeatCountsPassesOfImageTilesIn64Bits) {
  const std::vector<std::byte> bytes = BytesOf({
      0x01, 0x00, 0x00, 0x00,                          // The frame.
      0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // One product.
      0x0c, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,  // 2³² + 12 passes.
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // No device.
      0x00, 0x00,                                      // No sampled wait.
      0x00,                                            // No compile.
  });
  const auto beat = ReadHeartbeat(bytes);
  ASSERT_TRUE(beat.has_value()) << beat.error().message();
  EXPECT_EQ(beat->finished, (std::vector<ImageTilePassTotal>{
                                ImageTilePassTotal((1ULL << 32U) + 12)}));
}

// The payload of a leave whose cause is the byte `cause`, for the reason "no",
// with the error "io" and no figures.
std::vector<std::byte> LeaveOfCause(std::uint8_t cause) {
  return BytesOf({
      cause,                                            // The cause.
      0x02,  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // The reason's length.
      'n',   'o',                                       // The reason.
      0x02,  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,  // The error's length.
      'i',   'o',                                       // The error.
      0x00,                                             // No figures.
  });
}

// A leave's payload starts with its cause, in one byte: 0 for a render node
// that was asked to leave, 1 for one with a problem, and 2 for one of the other
// kind of device. The reason and the error
// follow, each its length in 64 bits and its characters. The last byte says
// whether figures follow.
TEST(ProtocolTest, ALeaveCrossesWithItsCauseFirst) {
  for (const auto& [cause, byte] :
       {std::pair{LeaveCause::kAsked, std::uint8_t{0}},
        std::pair{LeaveCause::kProblem, std::uint8_t{1}},
        std::pair{LeaveCause::kOtherKind, std::uint8_t{2}}}) {
    const std::vector<std::byte> bytes = LeaveOfCause(byte);
    const transport::ConnectionPair pair = transport::MakeConnectionPair();
    ASSERT_TRUE(Send(*pair.render_node, NodeBye{.cause = cause,
                                                .reason = "no",
                                                .message = "io",
                                                .figures = std::nullopt})
                    .has_value());
    EXPECT_EQ(Next(*pair.coordinator_node, MessageKind::kBye), bytes);

    const auto left = ReadBye(bytes);
    ASSERT_TRUE(left.has_value()) << left.error().message();
    EXPECT_EQ(left->cause, cause);
  }
}

// A leave has three causes, 0, 1 and 2. A leave whose cause is any larger byte
// is refused.
TEST(ProtocolTest, ALeaveOfACauseOutOfRangeIsRefused) {
  for (const std::uint8_t cause : {std::uint8_t{3}, std::uint8_t{255}}) {
    const auto left = ReadBye(LeaveOfCause(cause));
    ASSERT_FALSE(left.has_value()) << int{cause};
    EXPECT_EQ(left.error().code(), base::core::ErrorCode::kInvalidArgument);
  }
}

// A payload of the wrong length is refused. A zone's payload reads back
// whole. One byte more, or one byte less, does not read.
TEST(ProtocolTest, RefusesAPayloadOfTheWrongLength) {
  const transport::ConnectionPair pair = transport::MakeConnectionPair();
  ASSERT_TRUE(Send(*pair.coordinator_node,
                   HandedZone{.product = At(0, 0),
                              .passes = Passes(4, 6),
                              .film_interval = kFirstFilmInterval})
                  .has_value());
  std::vector<std::byte> payload = Next(*pair.render_node, MessageKind::kZone);
  const auto taken = ReadHandedZone(payload);
  ASSERT_TRUE(taken.has_value()) << taken.error().message();
  EXPECT_EQ(taken->passes.first, PassIndex(4));
  EXPECT_EQ(taken->passes.end, PassIndex(6));

  payload.push_back(std::byte{0});
  const auto longer = ReadHandedZone(payload);
  ASSERT_FALSE(longer.has_value());
  EXPECT_EQ(longer.error().code(), base::core::ErrorCode::kInvalidArgument);
  payload.resize(payload.size() - 2);
  EXPECT_FALSE(ReadHandedZone(payload).has_value());
}

}  // namespace
}  // namespace umbra::network::protocol
