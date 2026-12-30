// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a render node's stage maps the service's calls onto its session. See
// node_stage.h.
//
// 1. SyncFrame starts the frame in the session. The session reads what changed
//    in the scene, on the host, and holds the frame back from the devices.
//    SyncFrame returns the prim paths of the frame's products, the images to
//    render.
// 2. Views returns how each product's camera sees the frame: its camera
//    transforms, and the pixel aspect ratio of its file, as the sync found
//    them.
// 3. CommitFrame hands the frame to the devices. It returns whether each device
//    had memory for the frame, and how much memory it holds.
// 4. FinishFrame waits for the frame's products and ends the frame.
//    FrameFigures returns the figures that the session kept of the frame.
//
// 0. CompilePrograms has each device make its programs ready, one after
//    another, before the first frame. It adds up the times of the devices that
//    compiled theirs. One after another, the second GPU of a model finds in
//    OptiX's disk cache what the first compiled.
//
// Three functions belong to no step. Identity says which scene the stage is.
// LoadFigures says what opening it took. LiveFigures asks each device what it
// is doing now.
//
// None of these functions catches exceptions, and neither does OpenNodeStage.
// Each reaches OpenUSD, which may throw, only through the session's public
// functions. Those catch every exception
// (include/umbra/render/frontend/delegate/edge.h). The functions here add only
// copies of what the session returns.

#include "node_stage.h"

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/diagnostic/number_format.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/metric/frame_statistics.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/render_product.h"
#include "umbra/contract/stage_digest/stage_digest.h"
#include "umbra/contract/stage_identity/stage_identity.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/network/protocol/product_view.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/render_node.h"
#include "umbra/render/frontend/session/session.h"

namespace umbra {
namespace {

// The stage that a render node opens, over its session.
class SessionStage final : public network::service::NodeStage {
 public:
  // Takes `session`, opened with the service's ProductPasses on `devices`,
  // which outlive the stage.
  SessionStage(std::unique_ptr<render::frontend::session::Session> session,
               std::span<device::pipeline::Device* const> devices)
      : session_(std::move(session)), devices_(devices) {}

  [[nodiscard]] std::expected<contract::stage_identity::StageIdentity,
                              base::core::Error>
  Identity() const override {
    return session_->Layers().and_then(
        [](const std::vector<contract::stage_identity::LayerSource>& layers) {
          return contract::stage_digest::IdentityOf(layers);
        });
  }

  std::expected<std::vector<std::string>, base::core::Error> SyncFrame(
      base::quantity::FrameIndex number,
      std::optional<base::quantity::TimeCode> time_code) override {
    if (auto started = session_->StartFrame(number, time_code); !started) {
      return std::unexpected(started.error());
    }
    std::vector<std::string> paths;
    for (const contract::product::RenderProduct& product :
         session_->synced().products) {
      paths.push_back(product.path);
    }
    return paths;
  }

  [[nodiscard]] std::vector<network::protocol::ProductView> Views()
      const override {
    std::vector<network::protocol::ProductView> views;
    for (const contract::product::RenderProduct& product :
         session_->synced().products) {
      views.push_back({
          .world_to_camera = product.world_to_camera,
          .world_to_ndc = product.world_to_ndc,
          .file_pixel_aspect_ratio = product.file_pixel_aspect_ratio,
      });
    }
    return views;
  }

  std::expected<std::vector<network::protocol::DeviceCommit>, base::core::Error>
  CommitFrame() override {
    const auto committed = session_->CommitFrame();
    if (!committed.has_value()) {
      return std::unexpected(committed.error());
    }
    std::vector<network::protocol::DeviceCommit> devices;
    for (const contract::metric::DeviceCommitStatistics& device :
         committed->by_device) {
      devices.push_back({
          .fit = device.fit == contract::metric::CommitFit::kFits
                     ? network::protocol::DeviceFit::kFits
                     : network::protocol::DeviceFit::kSatOut,
          .held_bytes = device.figures.held_bytes,
          .held_by_kind = device.figures.held_by_kind,
      });
    }
    return devices;
  }

  [[nodiscard]] contract::metric::HeldByKind HostCopies() const override {
    return contract::metric::KindsOf(session_->synced_host_copies());
  }

  std::expected<void, base::core::Error> FinishFrame() override {
    return session_->FinishFrame();
  }

  [[nodiscard]] contract::metric::FrameStatistics FrameFigures()
      const override {
    return session_->statistics();
  }

  [[nodiscard]] contract::metric::LoadStatistics LoadFigures() const override {
    return session_->load_statistics();
  }

  [[nodiscard]] std::optional<contract::metric::PhaseTime> CompilePrograms()
      override {
    std::optional<contract::metric::PhaseTime> total;
    for (device::pipeline::Device* const device : devices_) {
      const auto compiled = device->CompilePrograms();
      if (!compiled.has_value()) {
        UMBRA_LOG_DEBUG(kDevice,
                        "{} cannot compile its programs, and fails again as "
                        "it renders: {}",
                        device->name(), compiled.error().message());
        continue;
      }
      if (compiled->has_value()) {
        UMBRA_LOG_DEBUG(kDevice, "{} compiled its programs in {}",
                        device->name(),
                        base::diagnostic::FormatDuration(**compiled));
        total = total.value_or(contract::metric::PhaseTime()) + **compiled;
      }
    }
    return total;
  }

  [[nodiscard]] std::vector<base::machine::LiveFigures> LiveFigures()
      const override {
    std::vector<base::machine::LiveFigures> figures;
    for (const device::pipeline::Device* const device : devices_) {
      figures.push_back(device->live());
    }
    return figures;
  }

 private:
  // The session the stage runs on. Never null.
  std::unique_ptr<render::frontend::session::Session> session_;
  // The devices the session renders on.
  std::span<device::pipeline::Device* const> devices_;
};

}  // namespace

std::expected<std::unique_ptr<network::service::NodeStage>, base::core::Error>
OpenNodeStage(const network::protocol::RunMessage& run,
              contract::pass::ProductPasses& passes,
              std::span<device::pipeline::Device* const> devices) {
  auto session = render::frontend::session::OpenSession(
      run.scene,
      {
          .settings = run.settings,
          .passes = &passes,
          .image_tile_order = run.image_tile_order,
          .crop = run.crop,
      },
      devices);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  return std::make_unique<SessionStage>(std::move(*session), devices);
}

}  // namespace umbra
