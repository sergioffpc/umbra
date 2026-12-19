// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference scenes, and how one is rendered. The built umbra executable
// renders a scene as a user runs it, in a process of its own, on the CPU
// device alone. The reference tests (reference_test.cc) render each scene to
// compare it with its reference image. The program that writes the reference
// images (write_references.cc) renders each scene to write its image.
//
// A reference scene is a USD stage in tests/references/, <scene>.usda. Its
// reference image is <scene>.exr beside it. Its render settings ask for one
// frame of one render product. The image is small, about 64 × 64 pixels, so
// that every preset renders it in seconds. It takes one sample per pixel.
//
// One sample per pixel makes the render repeat bit for bit:
//
// 1. A frame renders in sample passes from one counter. Pass s takes sample
//    s of every pixel
//    (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). So
//    two renders of a scene take the same samples, whatever the machine.
// 2. The passes of a frame fold as running means, in films copied while the
//    device renders. Which passes each copy holds depends on the timing of
//    the run. So the last bits of the means vary from run to run
//    (Determinism in docs/architecture.md).
// 3. One pass has nothing to fold. So a scene of one sample per pixel
//    renders the same bits on the same machine every time. Its reference
//    image is then rewritten as the same bytes.

#pragma once

#include <expected>
#include <filesystem>
#include <string>
#include <vector>

#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::references {

// Returns the directory of the reference scenes and their reference images,
// in the source tree.
[[nodiscard]] std::filesystem::path ScenesDirectory();

// Returns the path of the reference image of the scene `name`: <name>.exr,
// beside its scene.
[[nodiscard]] std::filesystem::path ReferenceOf(const std::string& name);

// Returns the names of the reference scenes, sorted. Each name is that of a
// <name>.usda in ScenesDirectory().
[[nodiscard]] std::vector<std::string> SceneNames();

// Renders the scene `name` with `umbra render --devices=cpu0`, its run
// directory under `root`. It returns the path of the OpenEXR file that umbra
// writes, the scene's one render product. On failure, the error says why. It
// includes umbra's output when umbra fails.
[[nodiscard]] std::expected<std::filesystem::path, std::string> RenderScene(
    const std::string& name, const std::filesystem::path& root);

}  // namespace umbra::references

UMBRA_ASSUME_NONNULL_END
