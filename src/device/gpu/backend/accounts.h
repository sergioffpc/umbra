// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What each byte of a GPU's memory is for. A GPU has a fixed amount of memory,
// and its device reports how much of it goes to points, to lights, to films,
// and so on (include/umbra/contract/metric/commit_figures.h). The CUDA bridge
// already counts the bytes of every buffer, and splits them into numbered
// accounts (include/umbra/base/bridge/cuda/owners.h). This file gives each kind
// of memory an account of its own. Every buffer names its account as it is
// allocated. So the device reports its bytes by kind without going through its
// buffers, and the kinds add up to all the bytes that it holds.

#pragma once

#include <cstddef>
#include <utility>

#include "umbra/base/bridge/cuda/owners.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/metric/commit_figures.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::device::gpu::backend {

static_assert(contract::metric::kMemoryKinds <=
                  base::bridge::cuda::kBufferAccounts,
              "every kind of memory has an account of its own");

// The account of the buffers that hold `kind`.
[[nodiscard]] constexpr base::bridge::cuda::BufferAccount AccountOf(
    contract::metric::MemoryKind kind) {
  return base::bridge::cuda::BufferAccount(std::to_underlying(kind));
}

// The held bytes of `counts`, by kind.
[[nodiscard]] inline contract::metric::HeldByKind HeldByKindOf(
    const base::bridge::cuda::BufferCounts& counts) {
  contract::metric::HeldByKind kinds;
  for (std::size_t kind = 0; kind < contract::metric::kMemoryKinds; ++kind) {
    kinds.bytes.at(kind) = counts.held_by_account.at(kind);
  }
  return kinds;
}

}  // namespace umbra::device::gpu::backend

UMBRA_ASSUME_NONNULL_END
