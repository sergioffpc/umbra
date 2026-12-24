// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a stage identity is computed, and how two are compared. What it is, and
// why, is in include/umbra/contract/provenance/stage_identity.h.
//
// IdentityOf computes an identity:
//
// 1. It takes the SHA-1 of each layer: of the layer's file, or of its text when
//    it has no file. It stops at the first file that cannot be read.
// 2. It asks OpenColorIO for the text of the process's config, and takes the
//    SHA-1 of that text.
//
// IdentityDifference compares the coordinator node's identity with a render
// node's. It first puts the layers of each into a map, from identifier to
// digest. A map is sorted, so the order in which the layers were listed no
// longer matters. Then it looks for a difference, and returns the first it
// finds:
//
// 1. It goes through the coordinator node's layers. Each has to be among the
//    render node's, with the same digest.
// 2. It goes through the render node's layers. Each has to be among the
//    coordinator node's. Step 1 has already compared the digests of the layers
//    that both have, so this step looks only at the identifiers.
// 3. It compares the digests of the two color configurations.

#include "umbra/contract/provenance/stage_identity.h"

#include <expected>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"

namespace umbra::contract::provenance {
namespace {

using ::umbra::base::core::Error;

// The SHA-1 of `layer`'s content: of its file, or of its text when it has no
// file. Fails when the file cannot be read.
std::expected<std::string, Error> DigestOf(const LayerSource& layer) {
  if (layer.file.empty()) {
    return base::bridge::oiio::Sha1(std::as_bytes(std::span(layer.text)));
  }
  return base::bridge::oiio::Sha1OfFile(layer.file);
}

// The digests of `layers`, keyed and sorted by identifier.
std::map<std::string, std::string> ByIdentifier(
    std::span<const LayerDigest> layers) {
  std::map<std::string, std::string> digests;
  for (const LayerDigest& layer : layers) {
    digests.emplace(layer.identifier, layer.sha1);
  }
  return digests;
}

}  // namespace

std::expected<std::vector<LayerDigest>, Error> DigestLayers(
    std::span<const LayerSource> layers) {
  std::vector<LayerDigest> digests;
  digests.reserve(layers.size());
  for (const LayerSource& layer : layers) {
    auto sha1 = DigestOf(layer);
    if (!sha1.has_value()) {
      return std::unexpected(sha1.error());
    }
    digests.push_back(
        {.identifier = layer.identifier, .sha1 = *std::move(sha1)});
  }
  return digests;
}

std::expected<ColorConfig, Error> ThisColorConfig() {
  return base::bridge::ocio::CurrentConfig().transform(
      [](const base::bridge::ocio::ConfigText& config) {
        return ColorConfig{
            .source = config.source,
            .sha1 =
                base::bridge::oiio::Sha1(std::as_bytes(std::span(config.text))),
        };
      });
}

std::expected<StageIdentity, Error> IdentityOf(
    std::span<const LayerSource> layers) {
  auto digests = DigestLayers(layers);
  if (!digests.has_value()) {
    return std::unexpected(digests.error());
  }
  auto color = ThisColorConfig();
  if (!color.has_value()) {
    return std::unexpected(color.error());
  }
  return StageIdentity{
      .layers = *std::move(digests),
      .color_config = *std::move(color),
  };
}

std::optional<std::string> IdentityDifference(const StageIdentity& expected,
                                              const StageIdentity& other) {
  const std::map<std::string, std::string> theirs = ByIdentifier(other.layers);
  for (const auto& [identifier, sha1] : ByIdentifier(expected.layers)) {
    const auto found = theirs.find(identifier);
    if (found == theirs.end()) {
      return std::format("another layers' digest: {} is missing", identifier);
    }
    if (found->second != sha1) {
      return std::format("another layers' digest: {} differs", identifier);
    }
  }
  const std::map<std::string, std::string> ours = ByIdentifier(expected.layers);
  for (const auto& [identifier, sha1] : theirs) {
    if (!ours.contains(identifier)) {
      return std::format(
          "another layers' digest: {} is not the coordinator node's",
          identifier);
    }
  }
  if (expected.color_config.sha1 != other.color_config.sha1) {
    return std::format(
        "another $OCIO: the coordinator node's is {}, the render node's {}",
        expected.color_config.source, other.color_config.source);
  }
  return std::nullopt;
}

}  // namespace umbra::contract::provenance
