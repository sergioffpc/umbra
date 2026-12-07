// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// A stage opened for a module built without exceptions and RTTI, which
// cannot include OpenUSD's headers: the coordinator, which reads a stage's
// render settings and the layers it used, and nothing else of it
// (docs/adr/0035-only-the-render-node-renders.md). OpenUSD's handle stays
// inside the bridge; what crosses is umbra's plain types
// (include/umbra/ext/usd/settings_prim.h). The stage itself is
// include/umbra/ext/usd/stage.h's.

#ifndef UMBRA_EXT_USD_SCENE_H_
#define UMBRA_EXT_USD_SCENE_H_

#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/ext/usd/settings_prim.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::usd {

// One layer a stage used, as a digest of the stage reads it
// (include/umbra/render/stage_identity.h): the file that holds it, or its
// text when no regular file does, as for an anonymous layer or one inside
// a package.
struct UsedLayer {
  // Its identifier: its path, or an anonymous layer's tag.
  std::string identifier;
  // The file that holds it; empty when no regular file does.
  std::string file;
  // Its text, when no file holds it; empty otherwise.
  std::string text;
};

// A stage opened with every payload loaded, as a render opens it, whose
// handle only the bridge sees. Movable; destroying it closes the stage.
class Scene {
 public:
  // Opens the stage of the file at `path`; fails as OpenStage does.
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
      std::string_view path, std::optional<double> time_code,
      std::string_view samples_name) const;

  // The stage's timeCodesPerSecond.
  [[nodiscard]] double time_codes_per_second() const;

  // See UsedLayersOf.
  [[nodiscard]] std::vector<UsedLayer> UsedLayers() const;

 private:
  // OpenUSD's handle, which only the bridge's sources see.
  struct Held;
  explicit Scene(std::unique_ptr<Held> held);

  std::unique_ptr<Held> held_;
};

}  // namespace umbra::ext::usd

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_USD_SCENE_H_
