// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Opening a stage, with OpenUSD's errors and exceptions as std::expected. It
// gives OpenUSD's own handle to the render delegate, the module that reads
// the scene through OpenUSD's types
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
//
// A stage is OpenUSD's composed scene: a root layer, the file, and every
// layer it brings in through sublayers, references and payloads, combined
// by USD's composition rules into one tree of prims. Payloads are the
// references a stage may leave unloaded to open quickly, and load later,
// prim by prim; a render needs all of them. A session layer is an empty,
// in-memory layer over the root for edits an application does not save; a
// render makes none.

#ifndef UMBRA_EXT_USD_STAGE_H_
#define UMBRA_EXT_USD_STAGE_H_

#include <pxr/pxr.h>
#include <pxr/usd/usd/common.h>

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/usd/scene.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::usd {

// Whether a stage opens with its payloads.
enum class Payloads : std::uint8_t {
  // Every payload loaded: the whole scene, as a render needs it.
  kLoaded,
  // None loaded: the layers that compose without them, until the caller
  // loads the prims it needs.
  kUnloaded,
};

// Opens the stage of the file at `path`, with its payloads as `payloads`
// says and no session layer. The errors of a stage that does not open become
// the returned error rather than log lines; those of a stage that opens are
// logged.
//
// Fails with kNotFound when the file does not exist, and kInvalidArgument
// when the file cannot be read or its stage does not open or compose.
[[nodiscard]] std::expected<PXR_NS::UsdStageRefPtr, core::Error> OpenStage(
    const std::string& path, Payloads payloads = Payloads::kLoaded);

// The layers `stage` used, as a digest reads them: each one's file, or its
// text when no regular file holds it, so that the same stage, opened by a
// render node's delegate or by its coordinator, gives both the same
// identity (include/umbra/render/stage_identity.h).
[[nodiscard]] std::vector<UsedLayer> UsedLayersOf(
    const PXR_NS::UsdStage& stage);

}  // namespace umbra::ext::usd

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_USD_STAGE_H_
