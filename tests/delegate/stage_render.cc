// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a test's stage is rendered: see tests/delegate/stage_render.h.
//
// 1. The libraries are initialized once per process, as umbra's commands
//    initialize them, those a render on the CPU reads alone. Under
//    ThreadSanitizer, OpenUSD runs its own work on one thread: its parallel
//    loops and dispatchers run on oneTBB through oneTBB's headers inlined
//    into its libraries, which are not instrumented, so TSan does not see
//    the waits that order its tasks, and reports races between them, and
//    between the stack they ran on and umbra's code that reuses it later
//    (as sanitizers/tsan.supp says of Embree). The devices and the render
//    keep their own threads.
// 2. A scratch directory of its own, under GoogleTest's temporary
//    directory, gets the stage's text as scene.usda.
// 3. OpenSession opens it on cpu0, or on the devices given, its products'
//    passes from a WholePasses: each product's feed hands out its every
//    pass, once its samples per pixel are known from the frame synced, its
//    devices hand their films over only once done, and the last partial
//    film, which holds them all, is kept, plane by plane, by the source of
//    its var.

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

#include "umbra/core/error.h"
#include "umbra/delegate/session.h"
#include "umbra/device/film_layout.h"
#include "umbra/device/host_film.h"
#include "umbra/device/pass_counter.h"
#include "umbra/device/pass_ranges.h"
#include "umbra/device/product_passes.h"
#include "umbra/ext/embree/embree.h"
#include "umbra/ext/ocio/ocio.h"
#include "umbra/ext/usd/usd.h"
#include "umbra/render/render_vars.h"
#include "umbra/render/stage_identity.h"

// Defined when ThreadSanitizer instruments the build, under which OpenUSD's
// work runs on one thread (see InitializeLibraries).
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#include <pxr/base/work/threadLimits.h>
#define UMBRA_STAGE_RENDER_UNDER_TSAN
#endif
#endif

namespace umbra::delegate {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// The libraries' initialization, run once for the whole process: OpenColorIO
// converts the stage's colors, OpenUSD opens it, and Embree builds the CPU
// device's BVHs.
std::expected<void, Error> InitializeLibraries() {
#ifdef UMBRA_STAGE_RENDER_UNDER_TSAN
  // Before OpenUSD's first parallel work, which loads its plugins.
  PXR_NS::WorkSetConcurrencyLimit(1);
#endif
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

// Every pass of one product, handed out in the batches the devices ask
// for, from pass 0 to its samples per pixel, once those are known: until
// then it hands out none, but no device asks before the frame is
// committed.
class AllPasses final : public device::PassFeed {
 public:
  // Hands out passes 0 to `count`, excluded.
  void SetCount(std::uint32_t count) {
    count_.store(count, std::memory_order_release);
  }

  [[nodiscard]] device::PassBatch Take(std::uint32_t size) override {
    const std::uint64_t count = count_.load(std::memory_order_acquire);
    const std::uint64_t first = next_.fetch_add(size);
    if (first >= count) {
      return {.first = 0, .end = 0};
    }
    return {.first = static_cast<std::uint32_t>(first),
            .end = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(first + size, count))};
  }

 private:
  // The passes to hand out, and the next one.
  std::atomic<std::uint32_t> count_{0};
  std::atomic<std::uint64_t> next_{0};
};

// A schedule that never asks for a partial film: each device hands its
// film over once, as it leaves the product.
class NoPartialFilms final : public device::FilmSchedule {
 public:
  void AfterBatch() override {}
  void AfterHandOver() override {}
};

}  // namespace

// The planes of one product's device films merged, by the source of their
// var, and the
// passes they hold.
struct ProductPlanes {
  // See ProductPlanes.
  std::map<device::VarSource, std::vector<float>> planes;
  device::PassRanges ranges;
};

class WholePasses final : public device::ProductPasses {
 public:
  // Gives each product of the frame syncing its feed, made on demand.
  [[nodiscard]] device::PassFeed* UMBRA_NULLABLE
  FeedOf(std::size_t index) override {
    const std::scoped_lock lock(mutex_);
    while (feeds_.size() <= index) {
      feeds_.emplace_back();
    }
    return &feeds_.at(index);
  }

  [[nodiscard]] device::FilmSchedule& Rendering(
      std::size_t index, device::PartialFilms& films) override {
    const std::scoped_lock lock(mutex_);
    films_[index] = &films;
    return schedule_;
  }

  void Finished(std::size_t index) override {
    device::PartialFilms* films = nullptr;
    {
      const std::scoped_lock lock(mutex_);
      films = films_.at(index);
    }
    ProductPlanes kept;
    static_cast<void>(films->Take([&kept](const device::FilmBuffers& film,
                                          const device::PassRanges& ranges) {
      for (const device::FilmVar& plane : film.vars) {
        kept.planes[plane.source].assign(plane.pixels.begin(),
                                         plane.pixels.end());
      }
      kept.ranges = ranges;
    }));
    const std::scoped_lock lock(mutex_);
    rendered_[index] = std::move(kept);
  }

  // Has each feed of the frame synced hand out the passes of its product
  // among `products`, and forgets the films of the frame rendered before.
  void Begin(std::span<const RenderProduct> products) {
    const std::scoped_lock lock(mutex_);
    for (std::size_t index = 0;
         index < std::min(products.size(), feeds_.size()); ++index) {
      feeds_.at(index).SetCount(
          products.subspan(index, 1).front().samples_per_pixel);
    }
    rendered_.clear();
  }

  // Forgets the feeds of the frame rendered, for the next frame's.
  void End() {
    const std::scoped_lock lock(mutex_);
    feeds_.clear();
    films_.clear();
  }

  // The planes of the `index`th product of the frame rendered last; null
  // when it has none.
  [[nodiscard]] const ProductPlanes* UMBRA_NULLABLE
  Rendered(std::size_t index) const {
    const std::scoped_lock lock(mutex_);
    const auto found = rendered_.find(index);
    return found != rendered_.end() ? &found->second : nullptr;
  }

 private:
  // Guards everything below; the devices' threads call in.
  mutable std::mutex mutex_;
  // One feed per product of the frame, made as the frame syncs; a deque,
  // so that a feed never moves.
  std::deque<AllPasses> feeds_;
  // The partial films of each product, from Rendering to Finished.
  std::map<std::size_t, device::PartialFilms*> films_;
  // The planes of each product of the frame rendered last.
  std::map<std::size_t, ProductPlanes> rendered_;
  NoPartialFilms schedule_;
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
    std::string_view usda, std::span<device::Device* const> devices) {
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
  auto session =
      OpenSession(render->scene_.string(),
                  LoadOptions{.settings = {}, .passes = render->passes_.get()},
                  render->devices_);
  if (!session.has_value()) {
    return std::unexpected(session.error());
  }
  render->session_ = std::move(*session);
  return render;
}

std::expected<void, Error> StageRender::RenderFrame(
    std::optional<double> time_code, std::uint32_t number) {
  passes_->End();
  if (auto started = session().StartFrame(number, time_code);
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
  const std::vector<RenderProduct>& products = settings_.products;
  const ProductPlanes* const UMBRA_NULLABLE planes = passes_->Rendered(product);
  if (product >= products.size() || planes == nullptr) {
    return {};
  }
  for (const RenderVar& each : products.at(product).vars) {
    if (each.name != var) {
      continue;
    }
    const std::optional<device::VarSource> source =
        render::RenderVarOf(each.source).rendered;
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
  // Open sets it before handing the render out.
  return *session_;
}

const RenderSettings& StageRender::settings() const { return settings_; }

const std::filesystem::path& StageRender::scene() const { return scene_; }

std::expected<render::StageIdentity, core::Error> StageRender::Identity()
    const {
  // Open sets it before handing the render out.
  return session_->Layers().and_then(
      [](const std::vector<render::LayerSource>& layers) {
        return render::IdentityOf(layers);
      });
}

const std::filesystem::path& StageRender::directory() const {
  return directory_;
}

}  // namespace umbra::delegate
