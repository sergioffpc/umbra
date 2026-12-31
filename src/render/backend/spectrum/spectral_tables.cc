// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a device gets its copy of the spectral tables. The build embedded the
// bytes of the tables in umbra. The copy is made by writing those bytes over
// the device's own tables.

#include "umbra/render/backend/spectrum/spectral_tables.h"

#include <algorithm>
#include <cstddef>
#include <span>

#include "umbra/base/core/safety.h"

namespace umbra::render::backend::spectrum {

// The bytes of a SpectralTables. The build's generated source defines them
// (src/render/backend/spectrum/CMakeLists.txt).
std::span<const char> EmbeddedSpectralTables();

void InitializeSpectralTables(SpectralTables& tables) {
  const std::span<const std::byte> embedded =
      std::as_bytes(EmbeddedSpectralTables());
  // SAFETY: `tables` is one object, so a span of one at its address is its own
  // bytes.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<std::byte> bytes =
      std::as_writable_bytes(std::span(&tables, 1));
  UMBRA_UNSAFE_BUFFER_END
  UMBRA_ASSERT(embedded.size() == bytes.size(),
               "the program that wrote them was built from the same header");
  std::ranges::copy(embedded, bytes.begin());
}

}  // namespace umbra::render::backend::spectrum
