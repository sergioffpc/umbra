// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a render node goes through the frames of a run
// (include/umbra/network/service/render_node.h). The test plays the coordinator
// node, message by message, over a network in memory. The render node's stage
// renders nothing, and writes down what the render node asks of it.
//
// A render node syncs frame N+1 on its host while its devices render frame N.
// So the devices never wait for a sync. It commits frame N+1 only once the
// coordinator node announces it, which it does once it holds every pass of N.
// So no device ever holds two frames. The order of the lines that the stage
// wrote down shows both.
//
// Before it commits a frame, the render node checks that the announced products
// are those that its own sync found. Otherwise the passes of one image would go
// into another.

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "in_memory_transport.h"
#include "umbra/base/core/error.h"
#include "umbra/base/identity/network.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/device_kind.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/protocol/render_node_figures.h"
#include "umbra/network/service/render_node.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

namespace umbra::network::service {
namespace {

using ::umbra::network::transport::MessageKind;

// Records what the stage was asked, in order, as lines such as "sync 1",
// "commit 1" and "finish 0".
class StageLog {
 public:
  void Add(std::string line) {
    {
      const std::scoped_lock lock(mutex_);
      lines_.push_back(std::move(line));
    }
    changed_.notify_all();
  }

  // The lines so far.
  [[nodiscard]] std::vector<std::string> Lines() const {
    const std::scoped_lock lock(mutex_);
    return lines_;
  }

  // Waits 10 s at most for `line`, and says whether it came.
  [[nodiscard]] bool AwaitLine(std::string_view line) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(10), [&] {
      return std::ranges::find(lines_, line) != lines_.end();
    });
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<std::string> lines_;
};

// A gate that the test opens. The stage's FinishFrame waits on it, so the
// frame renders until the test lets it end.
class Gate {
 public:
  void Open() {
    {
      const std::scoped_lock lock(mutex_);
      open_ = true;
    }
    changed_.notify_all();
  }

  void Await() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return open_; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool open_ = false;
};

// A stage of two devices that renders nothing. Each frame's products are
// `products`. The first device fits every frame. The second device sits out
// frame `sits_out`, if any. FinishFrame waits for `finish`, if any.
class LoggedStage final : public NodeStage {
 public:
  LoggedStage(StageLog& log, std::vector<std::string> products, Gate* finish,
              std::optional<std::uint32_t> sits_out)
      : log_(&log),
        products_(std::move(products)),
        finish_(finish),
        sits_out_(sits_out) {}

  std::expected<contract::provenance::StageIdentity, base::core::Error>
  Identity() const override {
    return contract::provenance::StageIdentity{};
  }

  std::expected<std::vector<std::string>, base::core::Error> SyncFrame(
      base::quantity::FrameIndex /*number*/,
      std::optional<base::quantity::TimeCode> time_code) override {
    synced_ = static_cast<std::uint32_t>(
        time_code.value_or(base::quantity::TimeCode()).Value());
    log_->Add(std::format("sync {}", synced_));
    // The figures name the frame they are of. A sync of frame N counts
    // 100 + N prims.
    figures_[synced_].sync.prims = contract::metric::PrimCount(100 + synced_);
    figures_[synced_].sync.host_copy_bytes = base::quantity::Bytes(3000);
    return products_;
  }

  std::expected<std::vector<protocol::DeviceCommit>, base::core::Error>
  CommitFrame() override {
    log_->Add(std::format("commit {}", synced_));
    rendering_ = synced_;
    // A commit of frame N takes N + 0.5 s. cpu0 holds 1000 bytes, and gpu0
    // 2000. The process's RSS is 10000 bytes at frame 0, 3500 after.
    contract::metric::FrameStatistics& frame = figures_[synced_];
    frame.commit.time = contract::metric::PhaseTime(synced_ + 0.5);
    frame.commit.rss_bytes = base::quantity::Bytes(synced_ == 0 ? 10000 : 3500);
    contract::metric::CommitFigures held;
    held.held_bytes = base::quantity::Bytes(1000);
    contract::metric::CommitFigures held_on_gpu;
    held_on_gpu.held_bytes = base::quantity::Bytes(2000);
    frame.commit.by_device = {
        {.name = "cpu0",
         .figures = held,
         .fit = contract::metric::CommitFit::kFits},
        {.name = "gpu0",
         .figures = held_on_gpu,
         .fit = sits_out_ == synced_ ? contract::metric::CommitFit::kSatOut
                                     : contract::metric::CommitFit::kFits},
    };
    return std::vector<protocol::DeviceCommit>{
        {.fit = protocol::DeviceFit::kFits,
         .held_bytes = base::quantity::Bytes(1000)},
        {.fit = sits_out_ == synced_ ? protocol::DeviceFit::kSatOut
                                     : protocol::DeviceFit::kFits,
         .held_bytes = base::quantity::Bytes()},
    };
  }

  std::expected<void, base::core::Error> FinishFrame() override {
    if (finish_ != nullptr) {
      finish_->Await();
    }
    log_->Add(std::format("finish {}", rendering_));
    // cpu0 renders 10 + N passes of frame N's product in 2 s. It waits
    // 0.25 s of those 2 s.
    contract::metric::ProductStatistics& product =
        figures_[rendering_].products.emplace_back();
    product.render.devices = {
        {.name = "cpu0",
         .passes = base::quantity::PassCount(10 + rendering_),
         .batches = base::quantity::BatchCount(7),
         .batch_time = contract::metric::PhaseTime(0.25),
         .time = contract::metric::PhaseTime(2.0),
         .waiting = contract::metric::PhaseTime(0.25),
         .dropped_samples = base::quantity::SampleTotal(0),
         .rays = {}}};
    finished_ = rendering_;
    return {};
  }

  contract::metric::FrameStatistics FrameFigures() const override {
    return figures_.at(finished_);
  }

  contract::metric::LoadStatistics LoadFigures() const override {
    contract::metric::LoadStatistics load;
    load.prims = contract::metric::PrimCount(42);
    return load;
  }

  std::optional<contract::metric::PhaseTime> CompilePrograms() override {
    return contract::metric::PhaseTime(8.125);
  }

 private:
  StageLog* log_;
  std::vector<std::string> products_;
  Gate* UMBRA_NULLABLE finish_;
  std::optional<std::uint32_t> sits_out_;
  // The frame synced last, and the frame committed last. Each is named by
  // its time code, which these tests' runs make equal to its number.
  std::uint32_t synced_ = 0;
  std::uint32_t rendering_ = 0;
  // The figures of each frame, by its number, and the frame finished
  // last.
  std::map<std::uint32_t, contract::metric::FrameStatistics> figures_;
  std::uint32_t finished_ = 0;
};

// A render node of two devices on a LoggedStage. It serves the
// coordinator node of `network` on its own thread.
class LoggedRenderNode {
 public:
  LoggedRenderNode(transport::InMemoryNetwork& network, StageLog& log,
                   std::vector<std::string> products, Gate* finish = nullptr,
                   std::optional<std::uint32_t> sits_out = std::nullopt)
      : thread_([this, &network, &log, products = std::move(products), finish,
                 sits_out] {
          auto link = network.Connect(transport::Endpoint{},
                                      base::identity::HostName("render-01"));
          if (!link.has_value()) {
            ADD_FAILURE() << link.error().message();
            return;
          }
          const RenderNode node{
              .devices = {{.name = "cpu0",
                           .kind = contract::metric::DeviceKind::kCpu,
                           .memory_bytes = base::quantity::Bytes()},
                          {.name = "cpu1",
                           .kind = contract::metric::DeviceKind::kCpu,
                           .memory_bytes = base::quantity::Bytes()}},
          };
          end_ = ServeRun(
              *link, node,
              [&](const protocol::RunMessage&, contract::pass::ProductPasses&)
                  -> std::expected<std::unique_ptr<NodeStage>,
                                   base::core::Error> {
                return std::make_unique<LoggedStage>(log, products, finish,
                                                     sits_out);
              });
        }) {}

  // Waits for the run to end, and returns how it ended.
  [[nodiscard]] RunEnd Join() {
    thread_.join();
    return end_;
  }

 private:
  RunEnd end_ = RunEnd::kCoordinatorNodeLost;
  std::thread thread_;
};

// Returns the payload of the next message on `connection` within 10 s.
// The message must be of `kind`. TakenZone requests and figures are skipped,
// unless `kind` is one of them.
std::vector<std::byte> Expect(transport::Connection& connection,
                              MessageKind kind) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(10));
    if (!received.has_value() ||
        received->status == transport::ReceiveStatus::kClosed) {
      ADD_FAILURE() << "closed while waiting for "
                    << transport::MessageKindName(kind);
      return {};
    }
    if (received->status == transport::ReceiveStatus::kMessage) {
      if ((received->kind == MessageKind::kZoneRequest ||
           received->kind == MessageKind::kFigures) &&
          received->kind != kind) {
        continue;
      }
      EXPECT_EQ(received->kind, kind)
          << transport::MessageKindName(received->kind);
      return {received->payload.begin(), received->payload.end()};
    }
  }
  ADD_FAILURE() << "no " << transport::MessageKindName(kind);
  return {};
}

// Returns the coordinator node's end of the render node's connection. The
// render node joins a run of `frames` frames and is accepted. Each frame's
// time code is its number.
transport::Link Admit(transport::InMemoryNetwork& network,
                      std::uint32_t frames) {
  std::optional<transport::Link> link;
  while (!link.has_value()) {
    auto accepted = network.Accept(std::chrono::milliseconds(10));
    EXPECT_TRUE(accepted.has_value());
    if (accepted.has_value() && accepted->has_value()) {
      link = std::move(**accepted);
    }
  }
  protocol::RunMessage run{.scene = "/scene.usda",
                           .settings = "/Render/final",
                           .time_codes = {},
                           .current_frame = base::quantity::FrameIndex(0)};
  for (std::uint32_t frame = 0; frame < frames; ++frame) {
    run.time_codes.emplace_back(frame);
  }
  EXPECT_TRUE(protocol::Send(*link->control, run).has_value());
  Expect(*link->control, MessageKind::kReady);
  EXPECT_TRUE(link->control->Send(MessageKind::kAccepted, {}).has_value());
  return *std::move(link);
}

// Announces frame `frame` of `products` on `connection`. The render node syncs
// frame `next` ahead, or none.
void Announce(transport::Connection& connection, std::uint32_t frame,
              std::vector<std::string> products,
              std::optional<std::uint32_t> next = std::nullopt) {
  ASSERT_TRUE(
      protocol::Send(connection,
                     protocol::FrameAnnouncement{
                         .frame = base::quantity::FrameIndex(frame),
                         .time_code = base::quantity::TimeCode(frame),
                         .products = std::move(products),
                         .next = next.transform([](std::uint32_t ahead) {
                           return base::quantity::FrameIndex(ahead);
                         }),
                     })
          .has_value());
}

// A render node syncs the next frame while one renders, and commits it on
// its announcement. The run has 2 frames, and frame 0 renders until the
// test opens the gate. Frame 1 syncs meanwhile. Frame 1 commits only after
// its announcement.
TEST(RenderNodeFramesTest,
     SyncsTheNextFrameWhileOneRendersAndCommitsItOnItsAnnouncement) {
  transport::InMemoryNetwork network;
  StageLog log;
  Gate finish;
  LoggedRenderNode node(network, log, {"/Render/beauty"}, &finish);
  transport::Link link = Admit(network, 2);
  transport::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"}, 1);
  const auto committed =
      protocol::ReadCommitted(Expect(connection, MessageKind::kCommitted));
  ASSERT_TRUE(committed.has_value());
  EXPECT_EQ(committed->frame.Value(), 0U);

  // Frame 0 renders until the gate opens. Frame 1 syncs meanwhile, and
  // waits for its announcement to commit.
  ASSERT_TRUE(log.AwaitLine("sync 1"));
  EXPECT_EQ(log.Lines(),
            (std::vector<std::string>{"sync 0", "commit 0", "sync 1"}));
  finish.Open();
  ASSERT_TRUE(log.AwaitLine("finish 0"));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(log.Lines().back(), "finish 0");

  Announce(connection, 1, {"/Render/beauty"});
  const auto next =
      protocol::ReadCommitted(Expect(connection, MessageKind::kCommitted));
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(next->frame.Value(), 1U);
  ASSERT_TRUE(link.control->Send(MessageKind::kEnd, {}).has_value());
  Expect(connection, MessageKind::kFigures);
  connection.Close();
  EXPECT_EQ(node.Join(), RunEnd::kRunEnded);
  EXPECT_EQ(log.Lines(),
            (std::vector<std::string>{"sync 0", "commit 0", "sync 1",
                                      "finish 0", "commit 1", "finish 1"}));
}

// A run may need no work of some of its frames, such as those that an earlier
// process finished. The coordinator node then names the frame that it announces
// next, and the render node syncs that one ahead. The case goes from frame 0 to
// frame 2 of 3.
TEST(RenderNodeFramesTest, SyncsAheadTheFrameThatTheAnnouncementNames) {
  transport::InMemoryNetwork network;
  StageLog log;
  LoggedRenderNode node(network, log, {"/Render/beauty"}, nullptr);
  transport::Link link = Admit(network, 3);
  transport::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"}, 2);
  Expect(connection, MessageKind::kCommitted);
  ASSERT_TRUE(log.AwaitLine("finish 0"));
  Announce(connection, 2, {"/Render/beauty"});
  const auto committed =
      protocol::ReadCommitted(Expect(connection, MessageKind::kCommitted));
  ASSERT_TRUE(committed.has_value());
  EXPECT_EQ(committed->frame.Value(), 2U);
  ASSERT_TRUE(link.control->Send(MessageKind::kEnd, {}).has_value());
  Expect(connection, MessageKind::kFigures);
  connection.Close();
  EXPECT_EQ(node.Join(), RunEnd::kRunEnded);
  EXPECT_EQ(log.Lines(),
            (std::vector<std::string>{"sync 0", "commit 0", "sync 2",
                                      "finish 0", "commit 2", "finish 2"}));
}

// A render node sends each frame's figures once the frame is over. Frame
// N's sync runs while N−1 renders, yet the sync's figures go with frame N.
// The figures go this way:
//
// 1. When the coordinator node announces N+1, the render node sends the figures
//    of frame N: its sync, its commit and its render.
// 2. Only the first frame's figures carry the load, and the compile of the
//    devices' programs.
// 3. The last frame's figures go as the run ends.
TEST(RenderNodeFramesTest, SendsEachFramesFiguresOnceTheFrameIsOver) {
  transport::InMemoryNetwork network;
  StageLog log;
  LoggedRenderNode node(network, log, {"/Render/beauty"}, nullptr, 1);
  transport::Link link = Admit(network, 2);
  transport::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"}, 1);
  Expect(connection, MessageKind::kCommitted);
  ASSERT_TRUE(log.AwaitLine("finish 0"));
  ASSERT_TRUE(log.AwaitLine("sync 1"));
  Announce(connection, 1, {"/Render/beauty"});
  const auto first =
      protocol::ReadFigures(Expect(connection, MessageKind::kFigures));
  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(first->frame.Value(), 0U);
  ASSERT_TRUE(first->load.has_value());
  EXPECT_EQ(first->load->prims.Value(), 42U);
  EXPECT_EQ(first->compile, contract::metric::PhaseTime(8.125));
  EXPECT_EQ(first->sync.prims.Value(), 100U);
  EXPECT_EQ(first->commit, contract::metric::PhaseTime(0.5));
  ASSERT_EQ(first->devices.size(), 2U);
  const protocol::DeviceFigures& cpu0 = first->devices.at(0);
  EXPECT_EQ(cpu0.name, "cpu0");
  EXPECT_EQ(cpu0.fit, contract::metric::CommitFit::kFits);
  EXPECT_EQ(cpu0.commit.held_bytes, base::quantity::Bytes(1000));
  ASSERT_EQ(cpu0.products.size(), 1U);
  EXPECT_EQ(cpu0.products.front().passes.Value(), 10U);
  EXPECT_EQ(cpu0.products.front().batches.Value(), 7U);
  EXPECT_EQ(cpu0.products.front().batch_time,
            contract::metric::PhaseTime(0.25));
  EXPECT_EQ(cpu0.products.front().time, contract::metric::PhaseTime(2.0));
  // cpu0 waits for passes, and waits from the frame's finish to its end.
  EXPECT_GE(cpu0.waiting, contract::metric::PhaseTime(0.25));
  // gpu0 renders nothing of frame 0.
  ASSERT_EQ(first->devices.at(1).products.size(), 1U);
  EXPECT_EQ(first->devices.at(1).products.front().passes.Value(), 0U);
  EXPECT_GT(first->peak_rss_bytes, base::quantity::Bytes());
  // The RSS less the host copies and cpu0's bytes. gpu0's bytes are not in
  // the RSS, so they are not taken out.
  EXPECT_EQ(first->rss_bytes, base::quantity::Bytes(10000));
  EXPECT_EQ(first->uncounted_bytes, base::quantity::Bytes(6000));

  Expect(connection, MessageKind::kCommitted);
  ASSERT_TRUE(log.AwaitLine("finish 1"));
  ASSERT_TRUE(link.control->Send(MessageKind::kEnd, {}).has_value());
  const auto last =
      protocol::ReadFigures(Expect(connection, MessageKind::kFigures));
  ASSERT_TRUE(last.has_value()) << last.error().message();
  EXPECT_EQ(last->frame.Value(), 1U);
  EXPECT_FALSE(last->load.has_value());
  EXPECT_FALSE(last->compile.has_value());
  EXPECT_EQ(last->sync.prims.Value(), 101U);
  EXPECT_EQ(last->commit, contract::metric::PhaseTime(1.5));
  // An RSS below what the figures count leaves nothing uncounted.
  EXPECT_EQ(last->rss_bytes, base::quantity::Bytes(3500));
  EXPECT_EQ(last->uncounted_bytes, base::quantity::Bytes());
  // gpu0 sits frame 1 out, so it has no render and no wait.
  EXPECT_EQ(last->devices.at(1).fit, contract::metric::CommitFit::kSatOut);
  EXPECT_TRUE(last->devices.at(1).products.empty());
  EXPECT_EQ(last->devices.at(1).waiting, contract::metric::PhaseTime(0.0));
  connection.Close();
  EXPECT_EQ(node.Join(), RunEnd::kRunEnded);
}

// A commit reports each device that fits or sits out a frame. cpu0 fits
// frame 0 and holds 1000 bytes. gpu0 sits frame 0 out.
TEST(RenderNodeFramesTest, ReportsEachDeviceThatFitOrSatOutAFrame) {
  transport::InMemoryNetwork network;
  StageLog log;
  LoggedRenderNode node(network, log, {"/Render/beauty"}, nullptr, 0);
  transport::Link link = Admit(network, 1);
  transport::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"});
  const auto committed =
      protocol::ReadCommitted(Expect(connection, MessageKind::kCommitted));
  ASSERT_TRUE(committed.has_value());
  ASSERT_EQ(committed->devices.size(), 2U);
  EXPECT_EQ(committed->devices.at(0).fit, protocol::DeviceFit::kFits);
  EXPECT_EQ(committed->devices.at(0).held_bytes, base::quantity::Bytes(1000));
  EXPECT_EQ(committed->devices.at(1).fit, protocol::DeviceFit::kSatOut);
  ASSERT_TRUE(link.control->Send(MessageKind::kEnd, {}).has_value());
  Expect(connection, MessageKind::kFigures);
  connection.Close();
  EXPECT_EQ(node.Join(), RunEnd::kRunEnded);
}

// A render node leaves, naming both lists, when the announced products
// differ from its own. The render node evaluates /Render/beauty and
// /Render/aux. The coordinator node announces /Render/beauty alone. The render
// node leaves without a commit, for a problem, and its run fails.
TEST(RenderNodeFramesTest, LeavesNamingBothListsWhenTheProductsDiffer) {
  transport::InMemoryNetwork network;
  StageLog log;
  LoggedRenderNode node(network, log, {"/Render/beauty", "/Render/aux"});
  transport::Link link = Admit(network, 1);
  transport::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"});
  const auto left = protocol::ReadBye(Expect(connection, MessageKind::kBye));
  ASSERT_TRUE(left.has_value());
  EXPECT_EQ(left->cause, protocol::LeaveCause::kProblem);
  EXPECT_NE(left->reason.find("/Render/beauty, /Render/aux"), std::string::npos)
      << left->reason;
  EXPECT_NE(left->reason.find("announced /Render/beauty"), std::string::npos)
      << left->reason;
  // The coordinator node closes the connection of a render node that left.
  connection.Close();
  EXPECT_EQ(node.Join(), RunEnd::kFailed);
  // The render node commits nothing.
  EXPECT_EQ(log.Lines(), (std::vector<std::string>{"sync 0"}));
}

}  // namespace
}  // namespace umbra::network::service
