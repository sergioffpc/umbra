// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Prototype of issue 1406, never to be merged. What the frontend tells the CPU
// device's texture simulation: the Ptex file of each material, by its path.

#pragma once

#include <cstdlib>
#include <map>
#include <mutex>
#include <string>

namespace umbra::proto {

// Whether the prototype runs, instead of a normal render.
inline bool Enabled() {
  static const bool kEnabled = std::getenv("UMBRA_PROTO") != nullptr;
  return kEnabled;
}

// The name of the primvar that holds each corner's (u, v) in its source face.
inline constexpr const char* kFaceUv = "proto:faceUv";

struct Textures {
  std::mutex mutex;
  std::map<std::string, std::string> file_of_material;
};

inline Textures& TheTextures() {
  static Textures textures;
  return textures;
}

}  // namespace umbra::proto
