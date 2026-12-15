// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A USD stage rendered end to end inside a test, through the public way in
// that a render node takes (include/umbra/delegate/session.h): the stage's
// text is written to a file of its own, OpenSession opens it on one CPU
// device, cpu0, or on the devices the test gives, and each RenderFrame
// starts a frame, commits it and finishes it, alone: it syncs the stage
// through Hydra, commits it to the devices and renders its products. The
// render stands in for the coordinator, handing every pass of each product
// out at once and keeping the last partial film of each, which holds them
// all, and which the test then reads by var: the image a coordinator would
// fold from the films of one render node. No product file is written; the
// scratch directory that holds the stage is removed with the render.
//
// A test that builds its stage in memory with OpenUSD hands it in as text,
// its root layer's ExportToString. One that edits the stage between frames
// edits the layer of scene(): OpenUSD's layer registry gives it the layer
// the session's stage holds.

#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/delegate/session.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"
#include "umbra/device/product_passes.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

// The passes of a whole render on one machine, as a coordinator with one
// render node would hand them: each product's every pass, its films kept
// whole; defined in the source.
class WholePasses;

// A session on one stage and cpu0, with the files it needs.
class StageRender {
 public:
  StageRender(const StageRender&) = delete;
  StageRender& operator=(const StageRender&) = delete;
  StageRender(StageRender&&) = delete;
  StageRender& operator=(StageRender&&) = delete;
  // Closes the session, then removes the scratch directory.
  ~StageRender();

  // Opens a session on the stage `usda`, the text of a .usda layer, after
  // initializing, once per process, the libraries a render needs
  // (OpenColorIO, OpenUSD and Embree). Fails as OpenSession does, or as
  // their initialization does, or with kUnavailable when the scratch
  // directory cannot be made.
  [[nodiscard]] static std::expected<std::unique_ptr<StageRender>, core::Error>
  Open(std::string_view usda);
  // Opens it as Open does, on `devices`, which outlive it, instead of cpu0
  // unless empty. Devices of the test's own are made after Initialize.
  [[nodiscard]] static std::expected<std::unique_ptr<StageRender>, core::Error>
  Open(std::string_view usda, std::span<device::Device* const> devices);

  // Initializes, once per process, the libraries a render needs, as Open
  // does: a CPU device made before holds no Embree device, and fails to
  // commit. Fails as their initialization does.
  [[nodiscard]] static std::expected<void, core::Error> Initialize();

  // Renders the frame at `time_code`, or at the default time for none, as the
  // frame `number` of a run, which its samples are drawn by, with no other
  // frame in progress: Session::StartFrame, every pass of each product
  // handed out, then Session::CommitFrame and Session::FinishFrame.
  [[nodiscard]] std::expected<void, core::Error> RenderFrame(
      std::optional<double> time_code = std::nullopt, std::uint32_t number = 0);

  // The pixels of the var named `var` of product `product`, in the
  // product's order, as the frame rendered last left them: the means of
  // every pass its devices rendered, valid until the next RenderFrame.
  // Empty when there is no such var, or when no device renders it, as for
  // a denoised var.
  [[nodiscard]] std::span<const float> Pixels(
      std::string_view var, std::size_t product = 0) const UMBRA_LIFETIMEBOUND;

  // The render settings of the frame rendered last, with its products, as
  // Session::synced gave them while it was in progress; empty before.
  [[nodiscard]] const RenderSettings& settings() const UMBRA_LIFETIMEBOUND;

  // The session, for what the methods above do not reach.
  [[nodiscard]] Session& session() UMBRA_LIFETIMEBOUND;

  // The .usda file that holds the stage's root layer.
  [[nodiscard]] const std::filesystem::path& scene() const UMBRA_LIFETIMEBOUND;

  // The identity of the session's stage, as a render node computes it to
  // join a coordinator's run: the session's layers digested by
  // render::IdentityOf (include/umbra/render/stage_identity.h). Fails as
  // Session::Layers and render::IdentityOf do.
  [[nodiscard]] std::expected<render::StageIdentity, core::Error> Identity()
      const;

  // The directory the products' relative files resolve against, which
  // holds scene() too.
  [[nodiscard]] const std::filesystem::path& directory() const
      UMBRA_LIFETIMEBOUND;

  // Takes the scratch `directory`, which holds `scene`; Open is the way to
  // build one, and this is public only for std::make_unique.
  StageRender(std::filesystem::path directory, std::filesystem::path scene);

 private:
  // Made first and destroyed last: the device outlives the session, and
  // the directory both.
  std::filesystem::path directory_;
  std::filesystem::path scene_;
  device::cpu::CpuDevice device_{0};
  // The devices the session renders on, which it keeps a view of: cpu0's,
  // or those Open was given.
  std::vector<device::Device*> devices_{&device_};
  // The passes the session renders, which outlive it; never null.
  std::unique_ptr<WholePasses> passes_;
  // Null until Open has opened it.
  std::unique_ptr<Session> UMBRA_NULLABLE session_;
  // See settings().
  RenderSettings settings_;
};

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END
