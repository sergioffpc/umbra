// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Opens a stage, and lists the files it is made of. This file owns what a stage
// is, and what value clips are. OpenUSD's errors and exceptions come back as
// std::expected. The render delegate takes OpenUSD's own handle to the stage,
// since it reads the scene through OpenUSD's types
// (docs/adr/0017-ext-is-a-thin-layer-over-each-dependency.md).
//
// Stages. The scene of a film is the work of many people. One models a chair,
// one places it, one lights the room. If they shared one file, only one could
// work at a time. So OpenUSD keeps their work in separate files, and combines
// the files when a program opens them. Each file is a layer. The combined
// result, one tree of prims, is the stage:
//
//   shot.usda, the root layer
//     ├── sublayer  ───▶ lighting.usda
//     ├── reference ───▶ chair.usda
//     └── payload   ───▶ city.usda
//             │
//             │  composition
//             ▼
//   one stage:  /World ─┬─ /World/Key     from lighting.usda
//                       ├─ /World/Chair   from chair.usda
//                       └─ /World/City    from city.usda
//
// The root layer is the file that the program opens. It brings in other layers
// in three ways:
// - a sublayer lies whole under the root, as if its content were part of it;
// - a reference puts the content of a layer at one prim of the tree;
// - a payload is a reference that a program may leave out.
//
// Those layers may bring in others in turn. Two layers may give different
// values to the same attribute of a prim. OpenUSD's composition rules say which
// value wins.
//
// Payloads let a program open a large stage quickly: it leaves them out, and
// loads them later, prim by prim, as it needs them. A render needs all of them.
//
// A program can also put a session layer over the root. It is an empty layer in
// memory, for edits that the program does not save. A render makes no such
// edits, so umbra opens stages without one.
//
// Value clips. An attribute that changes over time has time samples: a value at
// each of some time codes, the numbers in which OpenUSD counts time
// (include/umbra/base/quantity/time_code.h). A simulation, such as splashing
// water, has so many that one file would be enormous. Value clips split them
// over many layers. Each clip holds the prim's samples for one span of time:
//
//   time code   1             25            49            73
//               ├─ water.1 ───┼─ water.25 ──┼─ water.49 ──┤
//
// A prim names its clips in its metadata, under `clips`. That is a clip set,
// and a prim may have several. A clip set may also have a manifest, a layer
// that lists which attributes the clips give values to.
//
// Why umbra lists the clips. A coordinator node checks that each render node
// renders the same scene. It compares the content of every layer of the stage,
// the stage identity (include/umbra/contract/stage_identity/stage_identity.h).
// But clips are not combined into the tree when the stage opens. OpenUSD opens
// a clip only when a program first asks for a value from it. So the layers that
// OpenUSD reports depend on what the process has read so far, and two machines
// with the same files could report different ones. UsedLayersOf therefore lists
// the clips that every clip set names, opened or not.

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
// identity takes them (include/umbra/contract/stage_identity/stage_identity.h).
// Each layer gives its file, or its text when no regular file holds it. The
// layers and manifests of every clip set are listed, each once, whether or not
// a value was read from them. So the render delegate of a render node and the
// coordinator node get the same list from the same stage. A stage without clips
// lists the layers that OpenUSD reports as used.
[[nodiscard]] std::vector<UsedLayer> UsedLayersOf(
    const PXR_NS::UsdStage& stage);

}  // namespace umbra::base::bridge::usd

UMBRA_ASSUME_NONNULL_END
