// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a GPU copies a guiding field into its own memory. See field.h.
//
// 1. Upload each of the four arrays into a buffer of its own.
// 2. Make, on the host, a GuidingField whose views hold the buffers'
//    addresses, and the field's box and modes. The host never reads through
//    those views: they only travel to the GPU.
// 3. Upload that GuidingField, and wait for every upload.

#include "field.h"

#include <driver_types.h>

#include <array>
#include <cstddef>
#include <expected>
#include <span>
#include <utility>

#include "accounts.h"
#include "support.h"
#include "umbra/base/bridge/cuda/conversions.h"
#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/bridge/cuda/runtime.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/commit_figures.h"
#include "umbra/render/backend/guiding/chosen_region.h"
#include "umbra/render/backend/guiding/field_layout.h"
#include "umbra/render/backend/guiding/guiding_field.h"

namespace umbra::device::gpu::backend {

namespace guiding = render::backend::guiding;

namespace {

// A copy of `values` in the GPU's memory, counted under the guiding field,
// uploaded on `stream`.
template <typename T>
Result<base::bridge::cuda::DeviceBuffer> Copy(std::span<const T> values,
                                              cudaStream_t stream) {
  return base::bridge::cuda::DeviceBuffer::UploadOf(
      values, AccountOf(contract::metric::MemoryKind::kGuiding), stream);
}

// The view of `count` values of T at `buffer`'s address in the GPU's memory.
template <typename T>
std::span<const T> ViewOn(const base::bridge::cuda::DeviceBuffer& buffer,
                          std::size_t count) {
  const T* const first =
      static_cast<const T*>(base::bridge::cuda::PointerOf(buffer.address()));
  // SAFETY: the buffer holds a copy of `count` values of T, made by Copy;
  // only the GPU reads through the view.
  UMBRA_UNSAFE_BUFFER_BEGIN
  return {first, count};
  UMBRA_UNSAFE_BUFFER_END
}

}  // namespace

Result<HeldField> HeldField::Upload(const guiding::GuidingField& field,
                                    cudaStream_t stream) {
  HeldField held;
  auto copied =
      Copy(field.nodes, stream)
          .transform([&](auto buffer) { held.nodes_ = std::move(buffer); })
          .and_then([&] { return Copy(field.regions, stream); })
          .transform([&](auto buffer) { held.regions_ = std::move(buffer); })
          .and_then([&] { return Copy(field.neighbours, stream); })
          .transform([&](auto buffer) { held.neighbours_ = std::move(buffer); })
          .and_then([&] { return Copy(field.lobes, stream); })
          .transform([&](auto buffer) { held.lobes_ = std::move(buffer); });
  // The view lives until the wait below, which the upload of it needs.
  const std::array view = {
      guiding::GuidingField{
          .bounds = field.bounds,
          .nodes = ViewOn<guiding::Node>(held.nodes_, field.nodes.size()),
          .regions =
              ViewOn<guiding::Region>(held.regions_, field.regions.size()),
          .neighbours = ViewOn<guiding::Neighbour>(held.neighbours_,
                                                   field.neighbours.size()),
          .lobes = ViewOn<guiding::Lobe>(held.lobes_, field.lobes.size()),
          .lookup = field.lookup,
          .parallax = field.parallax,
      },
  };
  copied =
      std::move(copied)
          .and_then([&] {
            return Copy(std::span<const guiding::GuidingField>(view), stream);
          })
          .transform([&](auto buffer) { held.view_ = std::move(buffer); });
  // The wait stays outside the chain, which an error ends: a queued copy
  // reads the host's arrays when the stream reaches it.
  Result<void> waited = base::bridge::cuda::Synchronize(
      stream, "cannot upload the guiding field");
  if (!copied.has_value()) {
    return std::unexpected(std::move(copied.error()));
  }
  return std::move(waited).transform([&] { return std::move(held); });
}

}  // namespace umbra::device::gpu::backend
