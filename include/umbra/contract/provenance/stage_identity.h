// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stage identity: what makes two processes render the same scene. It
// holds a digest of each layer of the stage, and of the color configuration
// that the stage's colors convert through. This file owns the stage
// identity. A checkpoint records it
// (include/umbra/coordinator/checkpoint/checkpoint_file.h). A coordinator node
// compares it with each render node's before it accepts the render node
// (include/umbra/coordinator/run/coordinator_node.h).
//
// Layers. A stage is composed from its layers: the root file and every file
// it brings in. Its value clips' layers and manifests are among them. Each
// process reads them from its machine's own file system. So two processes
// that open one path may read different files. A render node's copy of a
// texture's layer may be a day older, for example. The two processes then
// render different scenes, and a film of passes from both is an image of
// neither. So each layer is named by its identifier and digested by the
// SHA-1 of its bytes. No two contents have the same SHA-1 by accident
// (base::bridge::oiio::Sha1). Two stages are the same only when they used the
// same layers, each with the same digest.
//
// Color configuration. Colors depend on the configuration besides the stage.
// Every color converts into ACEScg through the process's OpenColorIO config
// (include/umbra/base/bridge/ocio/ocio.h), which $OCIO names. So two processes
// of different configs give one stage different colors. The configuration is
// digested by the SHA-1 of its text, as OpenColorIO writes it. For people,
// it is named by where it was read from.

#pragma once

#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::contract::provenance {

// A layer of the stage, as a digest reads it.
struct LayerSource {
  // The layer's identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The file that holds the layer. It is empty when no regular file does, as
  // for an anonymous layer or one inside a package.
  std::string file;
  // The layer's text, when no file holds it; empty otherwise.
  std::string text;

  friend bool operator==(const LayerSource&, const LayerSource&) = default;
};

// A digest of one layer of the stage.
struct LayerDigest {
  // The layer's identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The SHA-1 of the layer's contents, in hex. It is of the file's bytes,
  // or of the text when no file backs the layer.
  std::string sha1;

  friend bool operator==(const LayerDigest&, const LayerDigest&) = default;
};

// The digests of `layers`, each of its layer's file or text. Fails when a
// file cannot be read.
[[nodiscard]] std::expected<std::vector<LayerDigest>, base::core::Error>
DigestLayers(std::span<const LayerSource> layers);

// The color configuration of a process, as the file description says.
struct ColorConfig {
  // Where the configuration was read from: the value of $OCIO, or the
  // built-in config's URI when $OCIO is unset.
  std::string source;
  // The SHA-1 of the configuration's text, in hex.
  std::string sha1;

  friend bool operator==(const ColorConfig&, const ColorConfig&) = default;
};

// The color configuration of this process. Fails with kUnavailable when
// OpenColorIO cannot load or write it.
[[nodiscard]] std::expected<ColorConfig, base::core::Error> ThisColorConfig();

// The stage identity, as the file description says.
struct StageIdentity {
  // A digest of each layer that the stage used or names through value
  // clips, in the order that base::bridge::usd::UsedLayersOf gives them.
  std::vector<LayerDigest> layers;
  // The configuration that the stage's colors convert through.
  ColorConfig color_config;

  friend bool operator==(const StageIdentity&, const StageIdentity&) = default;
};

// The identity of the stage of `layers` in this process: the layers'
// digests, and this process's color configuration. Fails as DigestLayers
// and ThisColorConfig do.
[[nodiscard]] std::expected<StageIdentity, base::core::Error> IdentityOf(
    std::span<const LayerSource> layers);

// What differs between `expected`, the coordinator node's identity, and
// `other`, a render node's. Both ends warn with it. It names the first
// difference found, in this order:
//
// 1. a layer of `expected` that `other` lacks or digests differently, the
//    first by identifier;
// 2. a layer of `other` that `expected` lacks, the first by identifier;
// 3. the color configurations, with both sides' sources.
//
// None when the identities are the same. The order of the layers counts for
// nothing. A stage's composition decides the scene, not the order in which
// the stage lists its layers.
[[nodiscard]] std::optional<std::string> IdentityDifference(
    const StageIdentity& expected, const StageIdentity& other);

}  // namespace umbra::contract::provenance

UMBRA_ASSUME_NONNULL_END
