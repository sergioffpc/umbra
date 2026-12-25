// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The stage identity: what a process of umbra says of the scene it opened, so
// that another process can tell whether it opened the same one. This file owns
// what a stage identity is, what it covers, and how two of them are compared.
//
// The problem. umbra may render one image on several machines. One process,
// the coordinator node, leads the render. The others, the render nodes, compute
// samples of the image, and the coordinator node averages them all
// (include/umbra/coordinator/run/coordinator_node.h). The scene does not travel
// between them. The coordinator node sends only the scene's path, and each
// render node opens that path on its own machine. The same path may lead to
// different files. One machine may hold a copy of the chair's file that is a
// day old, for example. That machine then renders yesterday's chair, the others
// render today's, and the average shows neither. No step fails, so nobody would
// know why the image is wrong.
//
// The solution. Each process describes the scene that it read in a few short
// texts, its stage identity. A render node sends its identity to the
// coordinator node before it renders anything. The coordinator node compares
// it with its own. If they differ, it refuses the render node, and says what
// differs.
//
// Digests. The files of a scene may be large, so the identity does not hold
// their contents. It holds a digest of each: a short text of fixed length,
// computed from all the bytes of the content. The same bytes always give the
// same digest. Two contents that differ, even in one character, do not get the
// same digest by accident. umbra uses the digest called SHA-1, which has 40
// hexadecimal digits. For example, a file of the one line "#usda 1.0" and a
// file of the one line "#usda 1.1" give:
//
//   #usda 1.0   244b076bdc191855409308325e18138688b6b513
//   #usda 1.1   41bf818409ce28331c3f83df4e9d4fcf135fcae7
//
// So two processes compare 40 digits instead of a whole file. A digest finds a
// wrong copy, and not a forged one (Sha1 in
// include/umbra/base/bridge/oiio/oiio.h).
//
// Layers. A scene is a stage, which OpenUSD combines from many files, its
// layers (include/umbra/base/bridge/usd/stage.h). A change in any of them may
// change the image. So the identity holds the digest of every layer, beside the
// layer's identifier, which is most often its path. The layers of the stage's
// value clips and their manifests count too, whether or not OpenUSD has opened
// them yet.
//
// Color configuration. The same layers can still give two images. The colors of
// a scene may be written in several color spaces, and umbra converts them all
// to one, ACEScg. The OpenColorIO config of the process says how to convert
// them. It is the file that the environment variable $OCIO names, or a config
// built into OpenColorIO (include/umbra/base/bridge/ocio/ocio.h). Two processes
// with different configs may give one scene different colors. So the identity
// also holds the digest of the config's text. Beside the digest is where the
// config was read from, for people to read.
//
// Comparison. Two identities are the same when they have the same layers, each
// with the same digest, and the same digest of the config. For example, with
// the digests cut to four digits:
//
//   layer or config     coordinator node   render node
//   /shots/a.usda       aaaa               aaaa          same
//   /assets/ball.usda   bbbb               dddd          differs
//   the config          cccc               cccc          same
//
// The coordinator node refuses this render node, because of the ball.
//
// What it does not cover. The identity knows nothing of a file that is neither
// a layer nor the config. The image file of a texture is one. Another is a
// file that the config names, such as a table of colors. When such a file
// differs between two machines, their identities are still the same.
//
// Checkpoints. A checkpoint is the file from which a stopped render goes on. It
// records the stage identity of its run. A render goes on from it only while
// the layers and the config have the same digests, and the config is read from
// the same place (include/umbra/coordinator/checkpoint/resume.h).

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

// A layer of the stage, and where its content is: what DigestLayers reads.
struct LayerSource {
  // The layer's identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The path of the file that holds the layer. It is empty when the layer has
  // no file of its own. An anonymous layer exists only in memory, and a layer
  // inside a package shares the package's file.
  std::string file;
  // The layer's content as text, when `file` is empty. It is empty too when the
  // layer cannot be found, as for a value clip whose file is missing.
  std::string text;

  friend bool operator==(const LayerSource&, const LayerSource&) = default;
};

// The digest of one layer of the stage, with the layer's name.
struct LayerDigest {
  // The layer's identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The SHA-1 of the layer's content, in 40 hexadecimal digits: of the bytes
  // of its file, or of its text when it has no file.
  std::string sha1;

  friend bool operator==(const LayerDigest&, const LayerDigest&) = default;
};

// Returns the digest of each of `layers`, in their order. It reads every file
// whole. Fails with kUnavailable when a file cannot be read.
[[nodiscard]] std::expected<std::vector<LayerDigest>, base::core::Error>
DigestLayers(std::span<const LayerSource> layers);

// The OpenColorIO config that a process converts colors with, by its digest.
struct ColorConfig {
  // Where the config was read from: the value of $OCIO, or
  // "ocio://cg-config-latest", OpenColorIO's built-in config, when $OCIO is
  // unset or empty. IdentityDifference does not compare it, since two machines
  // may keep the same config at two paths. The check of a resumed run does,
  // since a run resumes only as it was started
  // (include/umbra/coordinator/checkpoint/resume.h).
  std::string source;
  // The SHA-1 of the config's text, as OpenColorIO writes it, in 40 hexadecimal
  // digits.
  std::string sha1;

  friend bool operator==(const ColorConfig&, const ColorConfig&) = default;
};

// Returns the color configuration of this process. Fails with kUnavailable when
// OpenColorIO cannot load or write it.
[[nodiscard]] std::expected<ColorConfig, base::core::Error> ThisColorConfig();

// The scene that one process opened: its layers and its color configuration,
// by their digests. Use IdentityDifference to tell whether two processes opened
// the same scene. The operator == is stricter: it also compares the order of
// the layers, and the source of the color configuration.
struct StageIdentity {
  // The digest of each layer that the stage uses or names through value clips,
  // in the order that base::bridge::usd::UsedLayersOf gives them.
  std::vector<LayerDigest> layers;
  // The config that the process converts the stage's colors with.
  ColorConfig color_config;

  friend bool operator==(const StageIdentity&, const StageIdentity&) = default;
};

// Returns the identity of the stage made of `layers`, in this process: the
// digests of the layers, and this process's color configuration. Fails as
// DigestLayers and ThisColorConfig do.
[[nodiscard]] std::expected<StageIdentity, base::core::Error> IdentityOf(
    std::span<const LayerSource> layers);

// Returns what differs between `expected`, the coordinator node's identity, and
// `other`, a render node's, or nothing when they are the same. The coordinator
// node and the refused render node both show the text to the user, as a
// warning. It names one difference, the first in this order:
// 1. a layer of `expected` that `other` lacks, or has with another digest;
// 2. a layer of `other` that `expected` lacks;
// 3. the color configurations, with the source of each.
//
// Among several layers, the first is the first by identifier, in the order of
// their bytes. The order in which the two identities list their layers does not
// matter, because the names and the contents of the layers decide the scene.
[[nodiscard]] std::optional<std::string> IdentityDifference(
    const StageIdentity& expected, const StageIdentity& other);

}  // namespace umbra::contract::provenance

UMBRA_ASSUME_NONNULL_END
