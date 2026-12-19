// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Opens a stage, with OpenUSD's errors and exceptions turned into
// std::expected. It gives OpenUSD's own handle to the render delegate. The
// render delegate reads the scene through OpenUSD's types
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
//
// A stage is OpenUSD's composed scene: one tree of prims. It starts from a
// root layer, the file. The root layer brings in other layers through
// sublayers, references and payloads. USD's composition rules combine them
// all into the tree. Payloads are references that a stage may leave
// unloaded, to open quickly. The application loads them later, prim by
// prim. A render needs all of them. A session layer is an empty in-memory
// layer over the root. It holds edits that an application does not save. A
// render makes no such edits.
//
// Value clips are layers too. Composition does not bring them in: a prim's clip
// sets name them. A clip set is the prim's `clips` metadata. Each clip holds
// time samples of the prim for a span of time. The clip set's manifest says
// which attributes the clips sample. OpenUSD opens a clip's layer only when
// it first resolves a clipped value. So the layers OpenUSD reports as used
// depend on what the process read before. The layers of a stage identity
// must not depend on that. So UsedLayersOf lists the clips that each clip
// set names, opened or not.

#pragma once

#include <pxr/pxr.h>
#include <pxr/usd/usd/common.h>

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "umbra/base/bridge/usd/scene.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::usd {

// Whether a stage opens with its payloads loaded.
enum class Payloads : std::uint8_t {
  // Every payload is loaded: the whole scene, as a render needs it.
  kLoaded,
  // No payload is loaded. The stage holds the layers that compose without
  // payloads, until the caller loads the prims it needs.
  kUnloaded,
};

// Opens the stage of the file at `path`, with its payloads as `payloads`
// says, and no session layer. When the stage does not open, OpenUSD's
// errors become the returned error, not log lines. When the stage opens,
// OpenUSD's errors are logged.
//
// Fails with kNotFound when the file does not exist. Fails with
// kInvalidArgument when the file cannot be read, or its stage does not open
// or compose.
[[nodiscard]] std::expected<PXR_NS::UsdStageRefPtr, core::Error> OpenStage(
    const std::string& path, Payloads payloads = Payloads::kLoaded);

// Every layer that `stage` uses or names through value clips, as the stage
// identity digests them (include/umbra/contract/provenance/stage_identity.h).
// Each layer gives its file, or its text when no regular file holds it. So the
// same stage gives the same identity to a render node's render delegate and to
// its coordinator node. The clip layers and manifests of every clip set are
// listed, each once, whether or not a clipped value is resolved. A stage
// without clips lists the layers that OpenUSD reports as used.
[[nodiscard]] std::vector<UsedLayer> UsedLayersOf(
    const PXR_NS::UsdStage& stage);

}  // namespace umbra::base::bridge::usd

UMBRA_ASSUME_NONNULL_END
