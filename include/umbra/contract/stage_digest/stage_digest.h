// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a process computes the stage identity of the scene it opened. What a
// stage identity is, what it covers, and how two of them are compared is in
// include/umbra/contract/stage_identity/stage_identity.h.
//
// The identity holds two kinds of digest, and each comes from a bridge:
//
// - The digest of each layer is the SHA-1 of the layer's bytes: of its file, or
//   of its text when it has no file. OpenImageIO computes it
//   (include/umbra/base/bridge/oiio/oiio.h).
// - The digest of the color configuration is the SHA-1 of the config's text,
//   as OpenColorIO writes the config that the process loaded
//   (include/umbra/base/bridge/ocio/ocio.h).
//
// These functions sit in a module of their own, apart from the identity's
// values, so that a module that only carries or compares identities, as the
// network does, links neither library.

#pragma once

#include <expected>
#include <span>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/contract/stage_identity/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::stage_digest {

// Returns the digest of each of `layers`, in their order. It reads every file
// whole. Fails with kUnavailable when a file cannot be read.
[[nodiscard]] std::expected<std::vector<stage_identity::LayerDigest>,
                            base::core::Error>
DigestLayers(std::span<const stage_identity::LayerSource> layers);

// Returns the color configuration of this process. Fails with kUnavailable when
// OpenColorIO cannot load or write it.
[[nodiscard]] std::expected<stage_identity::ColorConfig, base::core::Error>
ThisColorConfig();

// Returns the identity of the stage made of `layers`, in this process: the
// digests of the layers, and this process's color configuration. Fails as
// DigestLayers and ThisColorConfig do.
[[nodiscard]] std::expected<stage_identity::StageIdentity, base::core::Error>
IdentityOf(std::span<const stage_identity::LayerSource> layers);

}  // namespace umbra::contract::stage_digest

UMBRA_ASSUME_NONNULL_END
