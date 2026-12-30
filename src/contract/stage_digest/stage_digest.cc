// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a stage identity is computed. What it is, and why, is in
// include/umbra/contract/stage_identity/stage_identity.h.
//
// IdentityOf computes an identity:
//
// 1. It takes the SHA-1 of each layer: of the layer's file, or of its text when
//    it has no file. It stops at the first file that cannot be read.
// 2. It asks OpenColorIO for the text of the process's config, and takes the
//    SHA-1 of that text.

#include "umbra/contract/stage_digest/stage_digest.h"

#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/bridge/ocio/ocio.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/error.h"
#include "umbra/contract/stage_identity/stage_identity.h"

namespace umbra::contract::stage_digest {
namespace {

using ::umbra::base::core::Error;
using ::umbra::contract::stage_identity::ColorConfig;
using ::umbra::contract::stage_identity::LayerDigest;
using ::umbra::contract::stage_identity::LayerSource;
using ::umbra::contract::stage_identity::StageIdentity;

// The SHA-1 of `layer`'s content: of its file, or of its text when it has no
// file. Fails when the file cannot be read.
std::expected<std::string, Error> DigestOf(const LayerSource& layer) {
  if (layer.file.empty()) {
    return base::bridge::oiio::Sha1(std::as_bytes(std::span(layer.text)));
  }
  return base::bridge::oiio::Sha1OfFile(layer.file);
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

}  // namespace umbra::contract::stage_digest
