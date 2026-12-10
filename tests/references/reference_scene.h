// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference scenes and how one is rendered: by the built umbra
// executable, as a user runs it, in a process of its own, on the CPU
// device alone. The reference tests (reference_test.cc) render each scene
// to compare it with its reference, and the program that writes the
// references (write_references.cc) renders each to write it.
//
// A reference scene is a USD stage of tests/references/, <scene>.usda,
// whose reference is <scene>.exr beside it. Its render settings ask for one
// frame of one product, small (64×64 pixels or so), so that every preset
// renders it in seconds, and of one sample per pixel. A frame renders in
// sample passes drawn from one counter, pass s taking sample s of every
// pixel (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md),
// so two renders of a scene take the same samples, whatever the machine.
// But the passes of a frame are folded as running means, in films copied
// while the device renders, and which passes each copy holds depends on
// the timing of the run: the last bits of the means vary from run to run
// (Determinism in docs/architecture.md). One pass has nothing to fold, so
// that a scene of one sample per pixel renders the same bits on the same
// machine every time, and its reference is rewritten as the same bytes.

#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::references {

// The directory of the reference scenes and their references, in the
// source tree.
[[nodiscard]] std::filesystem::path ScenesDirectory();

// The reference image of the scene `name`, <name>.exr beside its scene.
[[nodiscard]] std::filesystem::path ReferenceOf(const std::string& name);

// The names of the reference scenes, each a <name>.usda of
// ScenesDirectory(), sorted.
[[nodiscard]] std::vector<std::string> SceneNames();

// Renders the scene `name` with `umbra render --devices=cpu0`, writing its
// run directory under `root`, and gives the OpenEXR file it wrote, its one
// product. Fails with why, umbra's stderr included when it failed.
[[nodiscard]] std::expected<std::filesystem::path, std::string> RenderScene(
    const std::string& name, const std::filesystem::path& root);

}  // namespace umbra::references

UMBRA_ASSUME_NONNULL_END
