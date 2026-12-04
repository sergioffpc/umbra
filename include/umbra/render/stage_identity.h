// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// What makes two processes render the same scene: the identity of a stage,
// a digest of each of its layers, and of the color configuration its
// colors convert through. The owner of the stage's identity, which a
// checkpoint records (include/umbra/resume/checkpoint_file.h) and a
// coordinator compares with each render node's before it accepts it
// (include/umbra/coordinator/coordinator.h).
//
// A stage is composed from its layers, the root file and every file it
// brings in, each read from the machine's own file system. Two processes
// that open one path may read different files, as when a render node's
// copy of a texture's layer is a day older, and then render different
// scenes: a film of passes from both is an image of neither. So each
// layer is named by its identifier and digested by the SHA-1 of its bytes,
// which differ by accident in no two contents (ext::oiio::Sha1), and two
// stages are the same only when they used the same layers, each with the
// same digest.
//
// Colors depend on the configuration besides the stage: every color is
// converted into ACEScg through the OpenColorIO config of the process
// (include/umbra/ext/ocio/ocio.h), which $OCIO names, so two processes of
// different configs give one stage different colors. The configuration is
// digested by the SHA-1 of its text as OpenColorIO writes it, and named by
// where it was read from, for people.

#ifndef UMBRA_RENDER_STAGE_IDENTITY_H_
#define UMBRA_RENDER_STAGE_IDENTITY_H_

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render {

// A layer of the stage, as a digest reads it.
struct LayerSource {
  // Its identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The file that holds it; empty when no regular file does, as for an
  // anonymous layer or one inside a package.
  std::string file;
  // Its text, when no file holds it; empty otherwise.
  std::string text;

  friend bool operator==(const LayerSource&, const LayerSource&) = default;
};

// A digest of one layer of the stage.
struct LayerDigest {
  // The layer's identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The SHA-1 of its contents, in hex: of its file's bytes, or of its text
  // when no file backs it.
  std::string sha1;

  friend bool operator==(const LayerDigest&, const LayerDigest&) = default;
};

// The digests of `layers`: of each one's file, or of its text. Fails when a
// file cannot be read.
[[nodiscard]] std::expected<std::vector<LayerDigest>, core::Error> DigestLayers(
    std::span<const LayerSource> layers);

// The color configuration of a process, as above.
struct ColorConfig {
  // Where it was read from: the value of $OCIO, or the built-in config's
  // URI when $OCIO is unset.
  std::string source;
  // The SHA-1 of its text, in hex.
  std::string sha1;

  friend bool operator==(const ColorConfig&, const ColorConfig&) = default;
};

// The color configuration of this process. Fails with kUnavailable when
// OpenColorIO cannot load or write it.
[[nodiscard]] std::expected<ColorConfig, core::Error> ThisColorConfig();

// The identity of a stage, as above.
struct StageIdentity {
  // A digest of each layer the stage used, in the order the stage gives
  // them.
  std::vector<LayerDigest> layers;
  // The configuration its colors convert through.
  ColorConfig color_config;

  friend bool operator==(const StageIdentity&, const StageIdentity&) = default;
};

// The identity of the stage of `layers` in this process: their digests,
// and this process's color configuration. Fails as DigestLayers and
// ThisColorConfig do.
[[nodiscard]] std::expected<StageIdentity, core::Error> IdentityOf(
    std::span<const LayerSource> layers);

// What differs between `expected`, the coordinator's identity, and
// `other`, a render node's, for a warning on both ends: the first layer
// whose digest differs, that one used and not the other, or the color
// configurations, naming both sides' sources; none when they are the same.
// The order of the layers counts for nothing: a stage's composition, not
// the order it lists its layers in, decides the scene.
[[nodiscard]] std::optional<std::string> IdentityDifference(
    const StageIdentity& expected, const StageIdentity& other);

}  // namespace umbra::render

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_RENDER_STAGE_IDENTITY_H_
