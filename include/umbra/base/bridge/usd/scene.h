// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A stage opened for a module built without exceptions and RTTI. Such a
// module cannot include OpenUSD's headers. The coordinator node is that module.
// It reads a stage's render settings and the layers the stage used, and
// nothing else (docs/adr/0035-only-the-render-node-renders.md). OpenUSD's
// handle stays inside the bridge. Only umbra's plain types cross it
// (include/umbra/base/bridge/usd/settings_prim.h).
// include/umbra/base/bridge/usd/stage.h opens the stage itself.

#pragma once

#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/bridge/usd/settings_prim.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/quantity/time_code.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::usd {

// One layer that a stage used, or names through value clips (UsedLayersOf,
// include/umbra/base/bridge/usd/stage.h). The stage identity digests it
// (include/umbra/contract/provenance/stage_identity.h). The digest reads the
// file that holds the layer. When no regular file holds it, the digest reads
// its text, as for an anonymous layer or a layer inside a package. A clip whose
// asset path does not resolve has neither file nor text.
struct UsedLayer {
  // The layer's path, or an anonymous layer's tag. For a clip, the resolved
  // path, or the asset path as authored when it does not resolve.
  std::string identifier;
  // The regular file that holds the layer; empty when none does.
  std::string file;
  // The layer's text, when no file holds it and the layer can be read;
  // empty otherwise.
  std::string text;
};

// A stage opened with every payload loaded, as a render opens it. Only the
// bridge sees its handle. A Scene is movable, and destroying it closes the
// stage.
class Scene {
 public:
  // Opens the stage of the file at `path`. Fails as OpenStage does.
  [[nodiscard]] static std::expected<Scene, core::Error> Open(
      const std::string& path);

  Scene(Scene&&) noexcept;
  Scene& operator=(Scene&&) noexcept;
  Scene(const Scene&) = delete;
  Scene& operator=(const Scene&) = delete;
  ~Scene();

  // See SettingsPathOf.
  [[nodiscard]] std::expected<std::optional<std::string>, core::Error>
  SettingsPath(std::string_view given) const;

  // See ReadRenderSettings.
  [[nodiscard]] std::expected<SettingsPrim, core::Error> ReadSettings(
      std::string_view path, std::optional<quantity::TimeCode> time_code,
      std::string_view samples_name) const;

  // The stage's timeCodesPerSecond: how many time codes make one second.
  [[nodiscard]] quantity::TimeCodesPerSecond time_codes_per_second() const;

  // See UsedLayersOf.
  [[nodiscard]] std::vector<UsedLayer> UsedLayers() const;

 private:
  // OpenUSD's handle, which only the bridge's sources see.
  struct Held;
  // Takes ownership of `held`, which Open fills.
  explicit Scene(std::unique_ptr<Held> held);

  // The stage's handle; never null, except in a Scene moved from.
  std::unique_ptr<Held> held_;
};

}  // namespace umbra::base::bridge::usd

UMBRA_ASSUME_NONNULL_END
