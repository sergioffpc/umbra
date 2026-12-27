// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The reference scenes, and how one is rendered. The reference tests
// (reference_test.cc) render each scene to compare it with its reference image.
// The program that writes the reference images (write_references.cc) renders
// each scene to write its image.
//
// A reference scene is a USD stage in tests/references/, <scene>.usda. Its
// reference image is <scene>.exr beside it. The built umbra executable renders
// the scene as a user would, in a process of its own, on the CPU device alone.
// The scene's render settings ask for one frame of one image. The image is
// small, about 64 × 64 pixels, so that every build renders it in seconds, even
// a slow one with a sanitizer. It takes one sample per pixel. The image is
// noisy, but the noise is the same every time.
//
// Why one sample per pixel. The reference image lives in the repository.
// Writing it again, with nothing changed, should give the same file. With one
// sample per pixel, the render repeats to the last bit:
//
// 1. The random numbers of a sample are always the same. A frame renders in
//    sample passes, and pass s takes sample s of every pixel
//    (docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md). So two
//    renders of a scene take the same samples, on any machine.
// 2. With several passes, a pixel is the mean of its samples. A device adds
//    them in batches, whose sizes depend on how fast it renders at the time
//    (include/umbra/contract/film/host_film.h). Adding the same numbers in
//    other groups rounds differently. So the last bits of the mean vary from
//    run to run.
// 3. With one pass, there is no mean to take. The pixel is its sample, and the
//    same machine gives the same bits every time.
//
// Why no path guiding. Every reference scene turns it off
// (`umbra:pathGuiding = 0`). A guided frame learns its guiding field from the
// frame's own paths, and the training amplifies the rounding of the processor
// that runs it. So the noise of a guided render may differ between processors
// of other models, and a reference image would hold on one machine alone
// (docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md).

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
