// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a test's stage is rendered: see tests/delegate/stage_render.h.
//
// 1. The libraries are initialized once per process, as umbra's commands
//    initialize them, those a render on the CPU reads alone.
// 2. A scratch directory of its own, under GoogleTest's temporary
//    directory, gets the stage's text as scene.usda.
// 3. OpenSession opens it on cpu0, its products' relative files resolved
//    against the scratch directory.

#include "stage_render.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <atomic>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/delegate/checkpoint.h"
#include "umbra/delegate/session.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/ext/ocio/ocio.h"
#include "umbra/ext/usd/usd.h"

namespace umbra::delegate {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The libraries' initialization, run once for the whole process: OpenColorIO
// converts the stage's colors, OpenUSD opens it, and Embree builds the CPU
// device's BVHs.
std::expected<void, Error> InitializeLibraries() {
  static const std::expected<void, Error> kInitialized =
      ext::ocio::Initialize()
          .and_then(ext::usd::Initialize)
          .and_then(ext::embree::Initialize);
  return kInitialized;
}

// A new, empty directory of its own under GoogleTest's temporary directory,
// named after the process and a count, so that tests running at once in
// other processes never share one.
std::expected<std::filesystem::path, Error> MakeScratchDirectory() {
  static std::atomic<int> count = 0;
  std::filesystem::path directory =
      std::filesystem::path(::testing::TempDir()) /
      std::format("umbra_stage_render_{}_{}", ::getpid(), count++);
  std::error_code error;
  std::filesystem::remove_all(directory, error);
  if (!std::filesystem::create_directories(directory, error)) {
    return std::unexpected(
        Error(ErrorCode::kUnavailable,
              std::format("cannot create {}: {}", directory.string(),
                          error ? error.message() : "it exists")));
  }
  return directory;
}

}  // namespace

StageRender::StageRender(std::filesystem::path directory,
                         std::filesystem::path scene)
    : directory_(std::move(directory)), scene_(std::move(scene)) {}

StageRender::~StageRender() {
  session_.reset();
  std::error_code error;
  std::filesystem::remove_all(directory_, error);
}

std::expected<std::unique_ptr<StageRender>, Error> StageRender::Open(
    std::string_view usda) {
  if (auto initialized = InitializeLibraries(); !initialized.has_value()) {
    return std::unexpected(initialized.error());
  }
  auto directory = MakeScratchDirectory();
  if (!directory.has_value()) {
    return std::unexpected(directory.error());
  }
  std::filesystem::path scene = *directory / "scene.usda";
  {
    std::ofstream file(scene);
    file << usda;
    if (!file.flush()) {
      return std::unexpected(
          Error(ErrorCode::kUnavailable,
                std::format("cannot write {}", scene.string())));
    }
  }
  auto render = std::make_unique<StageRender>(*directory, std::move(scene));
  auto session =
      OpenSession(render->scene_.string(),
                  LoadOptions{.settings = {}, .directory = directory->string()},
                  render->devices_, {});
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  render->session_ = std::move(*session);
  return render;
}

std::expected<FrameEnd, Error> StageRender::RenderFrame(
    std::optional<double> frame) {
  return session().RenderFrame(frame);
}

std::span<const float> StageRender::Pixels(std::string_view var,
                                           std::size_t product) const {
  if (session_ == nullptr) {
    return {};
  }
  const std::vector<RenderedProduct> rendered = session_->Rendered();
  if (product >= rendered.size()) {
    return {};
  }
  for (const RenderedVar& each : rendered.at(product).vars) {
    if (each.var->name == var) {
      return each.pixels;
    }
  }
  return {};
}

Session& StageRender::session() {
  // Open sets it before handing the render out.
  return *session_;
}

const std::filesystem::path& StageRender::scene() const { return scene_; }

const std::filesystem::path& StageRender::directory() const {
  return directory_;
}

}  // namespace umbra::delegate
