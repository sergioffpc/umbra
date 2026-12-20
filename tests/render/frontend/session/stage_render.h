// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// StageRender renders a USD stage end to end inside a test. It takes the
// same public way in as a render node
// (include/umbra/render/frontend/session/session.h):
//
// 1. StageRender writes the stage's text to a file of its own.
// 2. OpenSession opens that file on one CPU device, cpu0, or on the devices
//    the test gives.
// 3. Each RenderFrame starts, commits and finishes one frame alone. It
//    syncs the stage through Hydra, commits it to the devices and renders
//    its products.
//
// StageRender stands in for the coordinator node. It hands out every pass of
// each product at once. It keeps the last partial film of each product,
// which holds every pass. The test reads that film by var. The result is
// the image a coordinator node folds from the partial films of one render node.
// StageRender writes no product file. It removes the scratch directory
// that holds the stage when it is destroyed.
//
// A test that builds its stage in memory with OpenUSD hands it in as text,
// from its root layer's ExportToString. A test that edits the stage between
// frames edits the layer at scene(). OpenUSD's layer registry gives the
// test the same layer that the session's stage holds.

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

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/pipeline/device.h"
#include "umbra/render/frontend/delegate/render_settings.h"
#include "umbra/render/frontend/session/session.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::frontend::session {

// Hands out the passes of a whole render on one machine, as a coordinator node
// with one render node does. Each product gets every pass, and its films
// stay whole. The source file defines it.
class WholePasses;

// A session on one stage, on cpu0 or the test's devices, with the files
// it needs.
class StageRender {
 public:
  StageRender(const StageRender&) = delete;
  StageRender& operator=(const StageRender&) = delete;
  StageRender(StageRender&&) = delete;
  StageRender& operator=(StageRender&&) = delete;
  // Closes the session, then removes the scratch directory.
  ~StageRender();

  // Opens a session on the stage `usda`, the text of a .usda layer. First
  // it initializes the libraries a render needs, once per process:
  // OpenColorIO, OpenUSD and Embree. Fails as OpenSession or that
  // initialization fails. Fails with kUnavailable when it cannot make the
  // scratch directory.
  [[nodiscard]] static std::expected<std::unique_ptr<StageRender>,
                                     base::core::Error>
  Open(std::string_view usda);
  // Opens a session as Open does, on `devices` instead of cpu0. An empty
  // `devices` means cpu0. The devices outlive the StageRender. A test makes
  // its own devices after Initialize.
  [[nodiscard]] static std::expected<std::unique_ptr<StageRender>,
                                     base::core::Error>
  Open(std::string_view usda,
       std::span<device::pipeline::Device* const> devices);

  // Initializes the libraries a render needs, once per process, as Open
  // does. A CPU device made before this holds no Embree device, and fails
  // to commit. Fails as that initialization fails.
  [[nodiscard]] static std::expected<void, base::core::Error> Initialize();

  // Renders the frame at `time_code`, or at the default time for none. The
  // frame is frame `number` of a run, which seeds its samples. No other
  // frame is in progress. The steps are Session::StartFrame, every pass of
  // each product handed out, Session::CommitFrame and Session::FinishFrame.
  [[nodiscard]] std::expected<void, base::core::Error> RenderFrame(
      std::optional<base::quantity::TimeCode> time_code = std::nullopt,
      std::uint32_t number = 0);

  // Returns the pixels of the var named `var` of product `product`, in the
  // product's order. They are the means of every pass the devices rendered
  // in the frame rendered last. They stay valid until the next RenderFrame.
  // Empty when there is no such var, or when no device renders it, as for a
  // denoised var.
  [[nodiscard]] std::span<const float> Pixels(
      std::string_view var, std::size_t product = 0) const UMBRA_LIFETIMEBOUND;

  // The render settings of the frame rendered last, with its products. They
  // are what Session::synced gave while that frame was in progress. Empty
  // before the first frame.
  [[nodiscard]] const delegate::RenderSettings& settings() const
      UMBRA_LIFETIMEBOUND;

  // The session, for what the methods above do not reach.
  [[nodiscard]] Session& session() UMBRA_LIFETIMEBOUND;

  // The .usda file that holds the stage's root layer.
  [[nodiscard]] const std::filesystem::path& scene() const UMBRA_LIFETIMEBOUND;

  // Returns the identity of the session's stage, as a render node computes
  // it to join a coordinator node's run. contract::provenance::IdentityOf
  // digests the session's layers
  // (include/umbra/contract/provenance/stage_identity.h). Fails as
  // Session::Layers and contract::provenance::IdentityOf fail.
  [[nodiscard]] std::expected<contract::provenance::StageIdentity,
                              base::core::Error>
  Identity() const;

  // The directory that the products' relative files resolve against. It
  // holds scene() too.
  [[nodiscard]] const std::filesystem::path& directory() const
      UMBRA_LIFETIMEBOUND;

  // Takes the scratch `directory`, which holds `scene`. Open is the way to
  // build a StageRender. This constructor is public only for
  // std::make_unique.
  StageRender(std::filesystem::path directory, std::filesystem::path scene);

 private:
  // The directory is made first and destroyed last. The device outlives
  // the session, and the directory outlives both.
  std::filesystem::path directory_;
  std::filesystem::path scene_;
  device::cpu::CpuDevice device_{base::identity::NumaNode{0}};
  // The devices the session renders on. The session keeps a view of them.
  // They are cpu0, or the devices Open was given.
  std::vector<device::pipeline::Device*> devices_{&device_};
  // The passes the session renders. They outlive the session. Never null.
  std::unique_ptr<WholePasses> passes_;
  // Null until Open opens the session.
  std::unique_ptr<Session> UMBRA_NULLABLE session_;
  // See settings().
  delegate::RenderSettings settings_;
};

}  // namespace umbra::render::frontend::session

UMBRA_ASSUME_NONNULL_END
