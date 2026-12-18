// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's stage maps the service's calls onto its session. See
// node_stage.h.
//
// 1. SyncFrame starts the frame in the session. The session syncs the
//    frame on the host and holds it back from the devices. SyncFrame
//    returns the products' prim paths.
// 2. Views returns each product's camera transforms and file pixel aspect
//    ratio, as the sync's commit of the products found them.
// 3. CommitFrame hands the frame to the devices. It returns each device's
//    fit and the memory it holds.
// 4. FinishFrame waits for the frame's products and ends the frame.
//    FrameFigures returns the figures that the session kept of the frame.
//
// None of these functions catches exceptions, and neither does
// OpenNodeStage. Each reaches OpenUSD only through the session's public
// functions, which catch at the delegate's edge (src/delegate/edge.h). Each
// adds only copies of what those functions return.

#include "node_stage.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/live_devices.h"
#include "umbra/delegate/session.h"
#include "umbra/device/device.h"
#include "umbra/device/product_passes.h"
#include "umbra/remote/protocol.h"
#include "umbra/remote/render_node.h"
#include "umbra/render/frame_statistics.h"
#include "umbra/render/render_product.h"
#include "umbra/render/stage_identity.h"

namespace umbra {
namespace {

// The stage that a render node opens, over its session.
class SessionStage final : public remote::NodeStage {
 public:
  // Takes `session`, opened with the service's ProductPasses on `devices`,
  // which outlive the stage.
  SessionStage(std::unique_ptr<delegate::Session> session,
               std::span<device::Device* const> devices)
      : session_(std::move(session)), devices_(devices) {}

  [[nodiscard]] std::expected<render::StageIdentity, core::Error> Identity()
      const override {
    return session_->Layers().and_then(
        [](const std::vector<render::LayerSource>& layers) {
          return render::IdentityOf(layers);
        });
  }

  std::expected<std::vector<std::string>, core::Error> SyncFrame(
      std::uint32_t number, std::optional<double> time_code) override {
    if (auto started = session_->StartFrame(number, time_code); !started) {
      return std::unexpected(started.error());
    }
    std::vector<std::string> paths;
    for (const render::RenderProduct& product : session_->synced().products) {
      paths.push_back(product.path);
    }
    return paths;
  }

  [[nodiscard]] std::vector<remote::ProductView> Views() const override {
    std::vector<remote::ProductView> views;
    for (const render::RenderProduct& product : session_->synced().products) {
      views.push_back({
          .world_to_camera = product.world_to_camera,
          .world_to_ndc = product.world_to_ndc,
          .file_pixel_aspect_ratio = product.file_pixel_aspect_ratio,
      });
    }
    return views;
  }

  std::expected<std::vector<remote::DeviceCommit>, core::Error> CommitFrame()
      override {
    const auto committed = session_->CommitFrame();
    if (!committed.has_value()) {
      return std::unexpected(committed.error());
    }
    std::vector<remote::DeviceCommit> devices;
    for (const render::DeviceCommitStatistics& device : committed->by_device) {
      devices.push_back({
          .fit = device.fit == render::CommitFit::kFits
                     ? remote::DeviceFit::kFits
                     : remote::DeviceFit::kSatOut,
          .held_bytes = device.figures.held_bytes,
      });
    }
    return devices;
  }

  std::expected<void, core::Error> FinishFrame() override {
    return session_->FinishFrame();
  }

  [[nodiscard]] render::FrameStatistics FrameFigures() const override {
    return session_->statistics();
  }

  [[nodiscard]] render::LoadStatistics LoadFigures() const override {
    return session_->load_statistics();
  }

  [[nodiscard]] std::vector<core::LiveFigures> LiveFigures() const override {
    std::vector<core::LiveFigures> figures;
    for (const device::Device* const device : devices_) {
      figures.push_back(device->live());
    }
    return figures;
  }

 private:
  // The session the stage runs on. Never null.
  std::unique_ptr<delegate::Session> session_;
  // The devices the session renders on.
  std::span<device::Device* const> devices_;
};

}  // namespace

std::expected<std::unique_ptr<remote::NodeStage>, core::Error> OpenNodeStage(
    std::string_view scene, std::string_view settings,
    device::ProductPasses& passes, std::span<device::Device* const> devices) {
  auto session = delegate::OpenSession(
      scene, {.settings = std::string(settings), .passes = &passes}, devices);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  return std::make_unique<SessionStage>(std::move(*session), devices);
}

}  // namespace umbra
