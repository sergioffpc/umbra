// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests how a render node goes through the frames of a run
// (include/umbra/remote/render_node.h). The test scripts the coordinator node
// message by message over an InMemoryNetwork. The render node's stage
// renders nothing, and records what the render node asks of it.
//
// A render node syncs frame N+1 on its host while its devices render frame
// N. It commits frame N+1 on its devices only once the coordinator node
// announces N+1. The coordinator node announces N+1 once every pass of N is
// folded. So the render of one frame hides the sync of the next, and no
// device ever holds two frames. Before it commits a frame, the render node
// checks the announced products against its own evaluation of the
// settings.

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
#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/core/error.h"
#include "umbra/device/commit_figures.h"
#include "umbra/device/device_kind.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node.h"
#include "umbra/remote/render_node_figures.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/stage_identity.h"

namespace umbra::remote {
namespace {

using ::umbra::cluster::MessageKind;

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

  std::expected<render::StageIdentity, core::Error> Identity() const override {
    return render::StageIdentity{};
  }

  std::expected<std::vector<std::string>, core::Error> SyncFrame(
      std::uint32_t /*number*/, std::optional<double> time_code) override {
    synced_ = static_cast<std::uint32_t>(time_code.value_or(0.0));
    log_->Add(std::format("sync {}", synced_));
    // The figures name the frame they are of. A sync of frame N counts
    // 100 + N prims.
    figures_[synced_].sync.prims = 100 + synced_;
    return products_;
  }

  std::expected<std::vector<DeviceCommit>, core::Error> CommitFrame() override {
    log_->Add(std::format("commit {}", synced_));
    rendering_ = synced_;
    // A commit of frame N takes N + 0.5 s, and cpu0 holds 1000 bytes.
    render::FrameStatistics& frame = figures_[synced_];
    frame.commit.time = render::PhaseTime(synced_ + 0.5);
    device::CommitFigures held;
    held.held_bytes = 1000;
    frame.commit.by_device = {
        {.name = "cpu0", .figures = held, .fit = render::CommitFit::kFits},
        {.name = "cpu1",
         .figures = {},
         .fit = sits_out_ == synced_ ? render::CommitFit::kSatOut
                                     : render::CommitFit::kFits},
    };
    return std::vector<DeviceCommit>{
        {.fit = DeviceFit::kFits, .held_bytes = 1000},
        {.fit = sits_out_ == synced_ ? DeviceFit::kSatOut : DeviceFit::kFits,
         .held_bytes = 0},
    };
  }

  std::expected<void, core::Error> FinishFrame() override {
    if (finish_ != nullptr) {
      finish_->Await();
    }
    log_->Add(std::format("finish {}", rendering_));
    // cpu0 renders 10 + N passes of frame N's product in 2 s. It waits
    // 0.25 s of those 2 s.
    render::ProductStatistics& product =
        figures_[rendering_].products.emplace_back();
    product.render.devices = {{.name = "cpu0",
                               .passes = 10 + rendering_,
                               .batches = 7,
                               .batch_time = render::PhaseTime(0.25),
                               .time = render::PhaseTime(2.0),
                               .waiting = render::PhaseTime(0.25),
                               .dropped_samples = 0}};
    finished_ = rendering_;
    return {};
  }

  render::FrameStatistics FrameFigures() const override {
    return figures_.at(finished_);
  }

  render::LoadStatistics LoadFigures() const override {
    render::LoadStatistics load;
    load.prims = 42;
    return load;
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
  std::map<std::uint32_t, render::FrameStatistics> figures_;
  std::uint32_t finished_ = 0;
};

// A render node of two devices on a LoggedStage. It serves the
// coordinator node of `network` on its own thread.
class LoggedRenderNode {
 public:
  LoggedRenderNode(cluster::InMemoryNetwork& network, StageLog& log,
                   std::vector<std::string> products, Gate* finish = nullptr,
                   std::optional<std::uint32_t> sits_out = std::nullopt)
      : thread_([this, &network, &log, products = std::move(products), finish,
                 sits_out] {
          auto link = network.Connect(cluster::Endpoint{});
          if (!link.has_value()) {
            ADD_FAILURE() << link.error().message();
            return;
          }
          const RenderNode node{
              .host = "render-01",
              .devices = {{.name = "cpu0",
                           .kind = device::DeviceKind::kCpu,
                           .memory_bytes = 0},
                          {.name = "cpu1",
                           .kind = device::DeviceKind::kCpu,
                           .memory_bytes = 0}},
          };
          end_ = ServeRun(
              *link, node,
              [&](std::string_view, std::string_view, device::ProductPasses&)
                  -> std::expected<std::unique_ptr<NodeStage>, core::Error> {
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
// The message must be of `kind`. Block requests and figures are skipped,
// unless `kind` is one of them.
std::vector<std::byte> Expect(cluster::Connection& connection,
                              MessageKind kind) {
  const auto until =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < until) {
    const auto received = connection.Receive(std::chrono::milliseconds(10));
    if (!received.has_value() ||
        received->status == cluster::ReceiveStatus::kClosed) {
      ADD_FAILURE() << "closed while waiting for "
                    << cluster::MessageKindName(kind);
      return {};
    }
    if (received->status == cluster::ReceiveStatus::kMessage) {
      if ((received->kind == MessageKind::kBlockRequest ||
           received->kind == MessageKind::kFigures) &&
          received->kind != kind) {
        continue;
      }
      EXPECT_EQ(received->kind, kind)
          << cluster::MessageKindName(received->kind);
      return {received->payload.begin(), received->payload.end()};
    }
  }
  ADD_FAILURE() << "no " << cluster::MessageKindName(kind);
  return {};
}

// Returns the coordinator node's end of the render node's connection. The
// render node joins a run of `frames` frames and is accepted. Each frame's
// time code is its number.
cluster::Link Admit(cluster::InMemoryNetwork& network, std::uint32_t frames) {
  std::optional<cluster::Link> link;
  while (!link.has_value()) {
    auto accepted = network.Accept(std::chrono::milliseconds(10));
    EXPECT_TRUE(accepted.has_value());
    if (accepted.has_value() && accepted->has_value()) {
      link = std::move(**accepted);
    }
  }
  RunMessage run{.scene = "/scene.usda",
                 .settings = "/Render/final",
                 .time_codes = {},
                 .current_frame = 0};
  for (std::uint32_t frame = 0; frame < frames; ++frame) {
    run.time_codes.emplace_back(frame);
  }
  EXPECT_TRUE(Send(*link->control, run).has_value());
  Expect(*link->control, MessageKind::kJoin);
  EXPECT_TRUE(link->control->Send(MessageKind::kAccepted, {}).has_value());
  return *std::move(link);
}

// Announces frame `frame` of `products` on `connection`.
void Announce(cluster::Connection& connection, std::uint32_t frame,
              std::vector<std::string> products) {
  ASSERT_TRUE(Send(connection,
                   FrameAnnouncement{
                       .frame = frame,
                       .time_code = frame,
                       .products = std::move(products),
                   })
                  .has_value());
}

// A render node syncs the next frame while one renders, and commits it on
// its announcement. The run has 2 frames, and frame 0 renders until the
// test opens the gate. Frame 1 syncs meanwhile. Frame 1 commits only after
// its announcement.
TEST(RenderNodeFramesTest,
     SyncsTheNextFrameWhileOneRendersAndCommitsItOnItsAnnouncement) {
  cluster::InMemoryNetwork network;
  StageLog log;
  Gate finish;
  LoggedRenderNode node(network, log, {"/Render/beauty"}, &finish);
  cluster::Link link = Admit(network, 2);
  cluster::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"});
  const auto committed =
      ReadCommitted(Expect(connection, MessageKind::kCommitted));
  ASSERT_TRUE(committed.has_value());
  EXPECT_EQ(committed->frame, 0U);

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
  const auto next = ReadCommitted(Expect(connection, MessageKind::kCommitted));
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(next->frame, 1U);
  ASSERT_TRUE(link.control->Send(MessageKind::kEnd, {}).has_value());
  Expect(connection, MessageKind::kFigures);
  connection.Close();
  EXPECT_EQ(node.Join(), RunEnd::kRunEnded);
  EXPECT_EQ(log.Lines(),
            (std::vector<std::string>{"sync 0", "commit 0", "sync 1",
                                      "finish 0", "commit 1", "finish 1"}));
}

// A render node sends each frame's figures once the frame is over. Frame
// N's sync runs while N−1 renders, yet the sync's figures go with frame N.
// The figures go this way:
//
// 1. When the coordinator node announces N+1, the render node sends the figures
//    of frame N: its sync, its commit and its render.
// 2. Only the first frame's figures carry the load.
// 3. The last frame's figures go as the run ends.
TEST(RenderNodeFramesTest, SendsEachFramesFiguresOnceTheFrameIsOver) {
  cluster::InMemoryNetwork network;
  StageLog log;
  LoggedRenderNode node(network, log, {"/Render/beauty"}, nullptr, 1);
  cluster::Link link = Admit(network, 2);
  cluster::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"});
  Expect(connection, MessageKind::kCommitted);
  ASSERT_TRUE(log.AwaitLine("finish 0"));
  ASSERT_TRUE(log.AwaitLine("sync 1"));
  Announce(connection, 1, {"/Render/beauty"});
  const auto first = ReadFigures(Expect(connection, MessageKind::kFigures));
  ASSERT_TRUE(first.has_value()) << first.error().message();
  EXPECT_EQ(first->frame, 0U);
  ASSERT_TRUE(first->load.has_value());
  EXPECT_EQ(first->load->prims, 42U);
  EXPECT_EQ(first->sync.prims, 100U);
  EXPECT_EQ(first->commit, render::PhaseTime(0.5));
  ASSERT_EQ(first->devices.size(), 2U);
  const DeviceFigures& cpu0 = first->devices.at(0);
  EXPECT_EQ(cpu0.name, "cpu0");
  EXPECT_EQ(cpu0.fit, render::CommitFit::kFits);
  EXPECT_EQ(cpu0.commit.held_bytes, 1000U);
  ASSERT_EQ(cpu0.products.size(), 1U);
  EXPECT_EQ(cpu0.products.front().passes, 10U);
  EXPECT_EQ(cpu0.products.front().batches, 7U);
  EXPECT_EQ(cpu0.products.front().batch_time, render::PhaseTime(0.25));
  EXPECT_EQ(cpu0.products.front().time, render::PhaseTime(2.0));
  // cpu0 waits for passes, and waits from the frame's finish to its end.
  EXPECT_GE(cpu0.waiting, render::PhaseTime(0.25));
  // cpu1 renders nothing of frame 0.
  ASSERT_EQ(first->devices.at(1).products.size(), 1U);
  EXPECT_EQ(first->devices.at(1).products.front().passes, 0U);
  EXPECT_GT(first->peak_rss_bytes, 0U);

  Expect(connection, MessageKind::kCommitted);
  ASSERT_TRUE(log.AwaitLine("finish 1"));
  ASSERT_TRUE(link.control->Send(MessageKind::kEnd, {}).has_value());
  const auto last = ReadFigures(Expect(connection, MessageKind::kFigures));
  ASSERT_TRUE(last.has_value()) << last.error().message();
  EXPECT_EQ(last->frame, 1U);
  EXPECT_FALSE(last->load.has_value());
  EXPECT_EQ(last->sync.prims, 101U);
  EXPECT_EQ(last->commit, render::PhaseTime(1.5));
  // cpu1 sits frame 1 out, so it has no render and no wait.
  EXPECT_EQ(last->devices.at(1).fit, render::CommitFit::kSatOut);
  EXPECT_TRUE(last->devices.at(1).products.empty());
  EXPECT_EQ(last->devices.at(1).waiting, render::PhaseTime(0.0));
  connection.Close();
  EXPECT_EQ(node.Join(), RunEnd::kRunEnded);
}

// A commit reports each device that fits or sits out a frame. cpu0 fits
// frame 0 and holds 1000 bytes. cpu1 sits frame 0 out.
TEST(RenderNodeFramesTest, ReportsEachDeviceThatFitOrSatOutAFrame) {
  cluster::InMemoryNetwork network;
  StageLog log;
  LoggedRenderNode node(network, log, {"/Render/beauty"}, nullptr, 0);
  cluster::Link link = Admit(network, 1);
  cluster::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"});
  const auto committed =
      ReadCommitted(Expect(connection, MessageKind::kCommitted));
  ASSERT_TRUE(committed.has_value());
  ASSERT_EQ(committed->devices.size(), 2U);
  EXPECT_EQ(committed->devices.at(0).fit, DeviceFit::kFits);
  EXPECT_EQ(committed->devices.at(0).held_bytes, 1000U);
  EXPECT_EQ(committed->devices.at(1).fit, DeviceFit::kSatOut);
  ASSERT_TRUE(link.control->Send(MessageKind::kEnd, {}).has_value());
  Expect(connection, MessageKind::kFigures);
  connection.Close();
  EXPECT_EQ(node.Join(), RunEnd::kRunEnded);
}

// A render node leaves, naming both lists, when the announced products
// differ from its own. The render node evaluates /Render/beauty and
// /Render/aux. The coordinator node announces /Render/beauty alone. The render
// node leaves without a commit, and its run fails.
TEST(RenderNodeFramesTest, LeavesNamingBothListsWhenTheProductsDiffer) {
  cluster::InMemoryNetwork network;
  StageLog log;
  LoggedRenderNode node(network, log, {"/Render/beauty", "/Render/aux"});
  cluster::Link link = Admit(network, 1);
  cluster::Connection& connection = *link.control;

  Announce(connection, 0, {"/Render/beauty"});
  const auto left = ReadLeave(Expect(connection, MessageKind::kLeave));
  ASSERT_TRUE(left.has_value());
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
}  // namespace umbra::remote
