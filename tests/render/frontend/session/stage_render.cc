// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a test's stage is rendered. tests/render/frontend/session/stage_render.h
// says what a StageRender is. It works in three steps:
//
// 1. Initialize the libraries once per process, as umbra's commands do.
//    Initialize only the libraries that a render on the CPU reads.
// 2. Make a scratch directory of its own, under GoogleTest's temporary
//    directory. Write the stage's text into it as scene.usda.
// 3. Open the session on cpu0, or on the devices given. A WholePasses
//    gives the products their passes:
//    a. Each product's feed hands out every pass, once the synced frame
//       gives its samples per pixel.
//    b. The devices hand their films over only once done.
//    c. WholePasses keeps the last partial film, which holds every pass.
//       It keeps the film plane by plane, by the source of each var.
//
// Under ThreadSanitizer. ThreadSanitizer (TSan) finds data that two threads
// touch at once with nothing to order them. It only sees the code that is
// compiled for it. OpenUSD's libraries are not. Their parallel loops run on
// oneTBB, whose code is inlined into them. So TSan does not see the waits that
// order OpenUSD's tasks. It reports races between the tasks, and with umbra's
// code that later reuses their stack. sanitizers/tsan.supp says the same of
// Embree. So under TSan OpenUSD runs its own work on one thread. The devices
// and the render keep their own threads.

#include "stage_render.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/base/bridge/embree/embree.h"
#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/bridge/usd/usd.h"
#include "umbra/base/core/error.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/film_layout.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/film/zone_pixels.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/pass/learning.h"
#include "umbra/contract/pass/pass_feed.h"
#include "umbra/contract/pass/product_passes.h"
#include "umbra/contract/product/render_vars.h"
#include "umbra/contract/stage_digest/stage_digest.h"
#include "umbra/contract/stage_identity/stage_identity.h"
#include "umbra/render/frontend/session/session.h"

// Defined when ThreadSanitizer instruments the build. OpenUSD's work then
// runs on one thread (see InitializeLibraries).
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#include <pxr/base/work/threadLimits.h>
#define UMBRA_STAGE_RENDER_UNDER_TSAN
#endif
#endif

namespace umbra::render::frontend::session {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;

// Initializes the libraries once for the whole process. OpenColorIO
// converts the stage's colors, OpenUSD opens the stage, and Embree builds
// the CPU device's BVHs.
std::expected<void, Error> InitializeLibraries() {
#ifdef UMBRA_STAGE_RENDER_UNDER_TSAN
  // Sets the limit before OpenUSD's first parallel work, which loads its
  // plugins.
  PXR_NS::WorkSetConcurrencyLimit(1);
#endif
  static const std::expected<void, Error> kInitialized =
      base::bridge::ocio::Initialize()
          .and_then(base::bridge::usd::Initialize)
          .and_then(base::bridge::embree::Initialize);
  return kInitialized;
}

// Makes a new, empty directory under GoogleTest's temporary directory. The
// name holds the process ID and a count. So tests that run at once in other
// processes never share a directory.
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

// Hands out the whole image of one product, with every pass, to the first
// device that asks. The passes run from 0 to the product's samples per pixel.
// Until that count is known, the feed hands out none. No device asks before
// the frame is committed.
class AllPasses final : public contract::pass::PassFeed {
 public:
  // Hands out passes 0 to `count`, `count` excluded.
  void SetCount(base::quantity::PassCount count) {
    count_.store(count.Value(), std::memory_order_release);
  }

  [[nodiscard]] contract::pass::TakenZone TakeZone(
      contract::product::Zone image, const contract::pass::ZoneLimit& /*limit*/,
      contract::pass::FeedIdle& /*idle*/) override {
    const std::uint32_t count = count_.load(std::memory_order_acquire);
    if (count == 0 || taken_.exchange(true)) {
      return {};
    }
    return {
        .zone = image,
        .passes = {.first = base::quantity::PassIndex(),
                   .end = base::quantity::PassIndex(count)},
    };
  }

 private:
  // The number of passes to hand out.
  std::atomic<std::uint32_t> count_{0};
  // Whether a device took the image.
  std::atomic<bool> taken_{false};
};

// A schedule that never asks for a partial film. Each device hands its
// film over once, as it leaves the product.
class NoPartialFilms final : public contract::product::FilmSchedule {
 public:
  void AfterBatch() override {}
  void AfterHandOver() override {}
};

}  // namespace

// The planes of one product's device films, merged and keyed by the source
// of their var, with the passes they hold.
struct ProductPlanes {
  // The pixels of each var, row by row, by the var's source.
  std::map<contract::product::VarSource, std::vector<float>> planes;
  // The passes that the planes hold, in each zone.
  contract::film::ZonePasses passes;
};

class WholePasses final : public contract::pass::ProductPasses {
 public:
  // Gives each product of the syncing frame its feed. Makes the feed on
  // demand.
  [[nodiscard]] contract::pass::PassFeed* UMBRA_NULLABLE
  FeedOf(base::quantity::ProductIndex product) override {
    const std::scoped_lock lock(mutex_);
    while (feeds_.size() <= product.Position()) {
      feeds_.emplace_back();
    }
    return &feeds_.at(product.Position());
  }

  [[nodiscard]] contract::product::FilmSchedule& Rendering(
      base::quantity::ProductIndex product,
      contract::pass::PartialFilms& films) override {
    const std::scoped_lock lock(mutex_);
    films_[product.Position()] = &films;
    return schedule_;
  }

  void Finished(base::quantity::ProductIndex product) override {
    contract::pass::PartialFilms* films = nullptr;
    {
      const std::scoped_lock lock(mutex_);
      films = films_.at(product.Position());
    }
    ProductPlanes kept;
    static_cast<void>(
        films->Take([&kept](const contract::film::FilmBuffers& film,
                            const contract::film::ZonePasses& passes,
                            const contract::film::FilmImageTiles& /*tiles*/) {
          for (const contract::product::FilmVar& plane : film.vars) {
            kept.planes[plane.source].assign(plane.pixels.begin(),
                                             plane.pixels.end());
          }
          kept.passes = passes;
        }));
    const std::scoped_lock lock(mutex_);
    rendered_[product.Position()] = std::move(kept);
  }

  // Sets each feed of the synced frame to hand out the passes of its
  // product in `products`. Forgets the films of the frame rendered before.
  void Begin(std::span<const delegate::RenderProduct> products) {
    const std::scoped_lock lock(mutex_);
    for (std::size_t index = 0;
         index < std::min(products.size(), feeds_.size()); ++index) {
      feeds_.at(index).SetCount(base::quantity::PassesOf(
          products.subspan(index, 1).front().samples_per_pixel));
    }
    rendered_.clear();
  }

  [[nodiscard]] contract::pass::FrameGuidance* UMBRA_NULLABLE
  Guidance() override {
    const std::scoped_lock lock(mutex_);
    return guidance_;
  }

  // Gives each frame synced from now on `guidance`, or none.
  void Guide(contract::pass::FrameGuidance* UMBRA_NULLABLE guidance) {
    const std::scoped_lock lock(mutex_);
    guidance_ = guidance;
  }

  // Forgets the feeds of the frame rendered, to make room for the next
  // frame's.
  void End() {
    const std::scoped_lock lock(mutex_);
    feeds_.clear();
    films_.clear();
  }

  // Returns the planes of the `index`th product of the frame rendered last.
  // Null when that product has none.
  [[nodiscard]] const ProductPlanes* UMBRA_NULLABLE
  Rendered(std::size_t index) const {
    const std::scoped_lock lock(mutex_);
    const auto found = rendered_.find(index);
    return found != rendered_.end() ? &found->second : nullptr;
  }

 private:
  // Guards every member below. The devices' threads call in.
  mutable std::mutex mutex_;
  // One feed per product of the frame, made as the frame syncs. A deque
  // holds them, so that a feed never moves.
  std::deque<AllPasses> feeds_;
  // The partial films of each product, from Rendering to Finished.
  std::map<std::size_t, contract::pass::PartialFilms*> films_;
  // The planes of each product of the frame rendered last.
  std::map<std::size_t, ProductPlanes> rendered_;
  // The schedule that every product gets.
  NoPartialFilms schedule_;
  // The guidance of each frame synced, or none.
  contract::pass::FrameGuidance* UMBRA_NULLABLE guidance_ = nullptr;
};

StageRender::StageRender(std::filesystem::path directory,
                         std::filesystem::path scene)
    : directory_(std::move(directory)),
      scene_(std::move(scene)),
      passes_(std::make_unique<WholePasses>()) {}

StageRender::~StageRender() {
  session_.reset();
  std::error_code error;
  std::filesystem::remove_all(directory_, error);
}

std::expected<void, Error> StageRender::Initialize() {
  return InitializeLibraries();
}

std::expected<std::unique_ptr<StageRender>, Error> StageRender::Open(
    std::string_view usda) {
  return Open(usda, {});
}

std::expected<std::unique_ptr<StageRender>, Error> StageRender::Open(
    std::string_view usda, std::span<device::pipeline::Device* const> devices) {
  return Open(usda, devices, std::nullopt);
}

std::expected<std::unique_ptr<StageRender>, Error> StageRender::Open(
    std::string_view usda, std::span<device::pipeline::Device* const> devices,
    const std::optional<contract::product::Crop>& crop) {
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
  if (!devices.empty()) {
    render->devices_.assign(devices.begin(), devices.end());
  }
  auto session = OpenSession(render->scene_.string(),
                             LoadOptions{
                                 .settings = {},
                                 .passes = render->passes_.get(),
                                 .crop = crop,
                             },
                             render->devices_);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  render->session_ = std::move(*session);
  return render;
}

std::expected<void, Error> StageRender::RenderFrame(
    std::optional<base::quantity::TimeCode> time_code, std::uint32_t number) {
  passes_->End();
  if (auto started =
          session().StartFrame(base::quantity::FrameIndex(number), time_code);
      !started.has_value()) {
    return std::unexpected(started.error());
  }
  settings_ = session().synced();
  passes_->Begin(settings_.products);
  if (auto committed = session().CommitFrame(); !committed.has_value()) {
    return std::unexpected(committed.error());
  }
  return session().FinishFrame();
}

std::span<const float> StageRender::Pixels(std::string_view var,
                                           std::size_t product) const {
  if (session_ == nullptr) {
    return {};
  }
  const std::vector<delegate::RenderProduct>& products = settings_.products;
  const ProductPlanes* const UMBRA_NULLABLE planes = passes_->Rendered(product);
  if (product >= products.size() || planes == nullptr) {
    return {};
  }
  for (const delegate::RenderVar& each : products.at(product).vars) {
    if (each.name != var) {
      continue;
    }
    const std::optional<contract::product::VarSource> source =
        contract::product::RenderVarOf(each.source).rendered;
    if (!source.has_value()) {
      return {};
    }
    const auto plane = planes->planes.find(*source);
    return plane != planes->planes.end() ? std::span<const float>(plane->second)
                                         : std::span<const float>();
  }
  return {};
}

Session& StageRender::session() {
  // Open sets the session before it returns the render.
  return *session_;
}

void StageRender::Guide(
    contract::pass::FrameGuidance* UMBRA_NULLABLE guidance) {
  passes_->Guide(guidance);
}

const delegate::RenderSettings& StageRender::settings() const {
  return settings_;
}

const std::filesystem::path& StageRender::scene() const { return scene_; }

std::expected<contract::stage_identity::StageIdentity, Error>
StageRender::Identity() const {
  // Open sets the session before it returns the render.
  return session_->Layers().and_then(
      [](const std::vector<contract::stage_identity::LayerSource>& layers) {
        return contract::stage_digest::IdentityOf(layers);
      });
}

const std::filesystem::path& StageRender::directory() const {
  return directory_;
}

}  // namespace umbra::render::frontend::session
