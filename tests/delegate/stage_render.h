// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A USD stage rendered end to end inside a test, through the public way in
// that umbra render takes (include/umbra/delegate/session.h): the stage's
// text is written to a file of its own, OpenSession opens it on one CPU
// device, cpu0, or on the devices the test gives, and each RenderFrame
// starts a frame and finishes it, alone:
// it syncs the stage through Hydra, commits it to the device and renders its
// products into the session's render buffers, which the test then reads by
// var. No product file is written: the session only checks that its
// directory is writable, a scratch directory removed with the render.
//
// A test that builds its stage in memory with OpenUSD hands it in as text,
// its root layer's ExportToString. One that edits the stage between frames
// edits the layer of scene(): OpenUSD's layer registry gives it the layer
// the session's stage holds.

#ifndef UMBRA_TESTS_DELEGATE_STAGE_RENDER_H_
#define UMBRA_TESTS_DELEGATE_STAGE_RENDER_H_

#include <cstddef>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/session.h"
#include "umbra/device/cpu/cpu_device.h"
#include "umbra/device/device.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::delegate {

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
  // unless empty, its products shown on `display`, if any, which outlives
  // it too. Devices of the test's own are made after Initialize.
  [[nodiscard]] static std::expected<std::unique_ptr<StageRender>, core::Error>
  Open(std::string_view usda, std::span<device::Device* const> devices,
       Display* UMBRA_NULLABLE display = nullptr);

  // Initializes, once per process, the libraries a render needs, as Open
  // does: a CPU device made before holds no Embree device, and fails to
  // commit. Fails as their initialization does.
  [[nodiscard]] static std::expected<void, core::Error> Initialize();

  // Renders frame `frame`, or the default time for none, with no other
  // frame in progress: ends the frame RenderFrame finished before, if any
  // (Session::EndFrame), then Session::StartFrame and Session::FinishFrame.
  [[nodiscard]] std::expected<FrameEnd, core::Error> RenderFrame(
      std::optional<double> frame = std::nullopt);

  // The pixels of the var named `var` of product `product`, in the
  // product's order, as the frame rendered last left them (RenderedVar):
  // valid until the next RenderFrame. Empty when there is no such var.
  [[nodiscard]] std::span<const float> Pixels(
      std::string_view var, std::size_t product = 0) const UMBRA_LIFETIMEBOUND;

  // The session, for what the methods above do not reach.
  [[nodiscard]] Session& session() UMBRA_LIFETIMEBOUND;

  // The .usda file that holds the stage's root layer.
  [[nodiscard]] const std::filesystem::path& scene() const UMBRA_LIFETIMEBOUND;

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
  // Null until Open has opened it.
  std::unique_ptr<Session> UMBRA_NULLABLE session_;
  // Whether a frame RenderFrame finished has yet to end.
  bool finished_ = false;
};

}  // namespace umbra::delegate

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_TESTS_DELEGATE_STAGE_RENDER_H_
