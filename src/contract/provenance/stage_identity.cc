// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a stage identity is digested and compared. What it is, and why, is in
// include/umbra/contract/provenance/stage_identity.h.
//
// IdentityDifference compares the layers as maps from identifier to digest,
// so their order counts for nothing:
//
// 1. A layer of the coordinator node's that the render node used with another
//    digest, or not at all.
// 2. A layer that the render node used and the coordinator node did not.
// 3. The color configurations, last, by the digests of their texts.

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

// The SHA-1 of `layer`'s contents: of its file, or of its text. Fails when
// the file cannot be read.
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
