// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The device of tests/render/frontend/session/full_gpu.h. Its figures are
// fixed, so that a test compares the words of a warning with literal text.

#include "full_gpu.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/machine/live_devices.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/contract/film/host_film.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/contract/pass/batch_log.h"
#include "umbra/contract/pass/image_tile_counter.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/pipeline/device.h"

namespace umbra::render::frontend::session::testing {
namespace {

constexpr base::quantity::Bytes kMiB(std::uint64_t{1} << 20U);

// See MakeFullGpu.
class FullGpu final : public device::pipeline::Device {
 public:
  [[nodiscard]] std::string_view name() const override { return "gpu0"; }

  [[nodiscard]] std::expected<void, base::core::Error> Commit(
      const contract::prim::ChangeSet& /*changes*/) override {
    return std::unexpected(base::core::Error(
        base::core::ErrorCode::kResourceExhausted, "cudaMalloc failed"));
  }

  [[nodiscard]] contract::metric::CommitFigures last_commit() const override {
    using enum contract::metric::MemoryKind;
    contract::metric::CommitFigures figures;
    figures.held_by_kind.at(kTextures) = kMiB * 9U;
    figures.held_by_kind.at(kStructures) = kMiB * 3U;
    figures.held_by_kind.at(kPoints) = kMiB;
    figures.held_by_kind.at(kCameras) = kMiB / 2U;
    figures.held_bytes = figures.held_by_kind.total();
    return figures;
  }

  // Renders nothing: no commit of the device ever fits.
  [[nodiscard]] std::expected<void, base::core::Error> Render(
      const contract::product::FrameParameters& /*frame*/,
      contract::pass::ImageTileCounter& /*passes*/,
      contract::film::HostFilm& /*film*/,
      contract::pass::BatchLog& /*batches*/) override {
    return {};
  }

 protected:
  [[nodiscard]] base::machine::LiveFigures HardwareFigures() const override {
    base::machine::LiveFigures figures;
    figures.memory_total = kMiB * 16U;
    return figures;
  }
};

}  // namespace

std::unique_ptr<device::pipeline::Device> MakeFullGpu() {
  return std::make_unique<FullGpu>();
}

}  // namespace umbra::render::frontend::session::testing
