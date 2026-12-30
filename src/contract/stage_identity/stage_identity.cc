// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How two stage identities are compared. What an identity is, and why, is in
// include/umbra/contract/stage_identity/stage_identity.h.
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

#include "umbra/contract/stage_identity/stage_identity.h"

#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>

namespace umbra::contract::stage_identity {
namespace {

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

}  // namespace umbra::contract::stage_identity
