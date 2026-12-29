// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a commit runs. include/umbra/render/frontend/commit/commit.h says what a
// commit is, and include/umbra/render/frontend/delegate/hydra.h why it follows
// the sync. The render settings come first, since they decide which cameras the
// devices need. The content of the frame follows. Last, the commit builds the
// change set.
//
// 1. Find the RenderSettings prim the render uses, and check its dicing rate,
//    how finely curved surfaces are cut
//    (include/umbra/render/frontend/subdivision/dicing.h).
// 2. Index the settings' camera, which gives it an id. Then convert the render
//    products, each of which indexes its own camera. Remove each held camera
//    that no settings or product sees through any more.
// 3. Commit the content:
//    a. Commit the materials that synced, then the lights. A prototype names
//       its materials by id, so the materials need their ids first.
//    b. Commit each mesh as a prototype. A prototype reads its materials, and
//       umbra's own materials are made on demand.
//    c. Remove the materials that no prototype reads any more. This waits until
//       every mesh is committed, since a later mesh may still read one.
// 4. Report the warnings of the cameras and the content. Then fail on the first
//    error that stops the render, a material's before a light's. Warn of light
//    linking last.
// 5. Build the change set as views of the host copies. The change set also
//    points into arrays that the builder keeps, so both are kept in one object.
//    a. Check the change set, when the ledger has a change set check
//       (include/umbra/device/validation/change_set_check.h).
//    b. Describe the change set in the debug log, when that is enabled.
//    Each device commits the change set later, as it moves to the frame
//    (include/umbra/device/pipeline/frame_render.h).
// 6. Recycle the ids this commit freed, for the next commit. The next commit
//    builds its change set only once every device has committed this one.
//    Record the shutter the prims were sampled over.

#include "umbra/render/frontend/commit/commit.h"

#include <pxr/usd/sdf/path.h>

#include <expected>
#include <format>
#include <memory>
#include <string>
#include <utility>

#include "commit_description.h"
#include "commit_geometry.h"
#include "commit_lights.h"
#include "commit_materials.h"
#include "commit_textures.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/contract/prim/change_set.h"
#include "umbra/contract/prim/prim_id.h"
#include "umbra/contract/product/frame_parameters.h"
#include "umbra/device/validation/change_set_check.h"
#include "umbra/render/frontend/commit/commit_cameras.h"
#include "umbra/render/frontend/commit/commit_products.h"
#include "umbra/render/frontend/commit/commit_warnings.h"
#include "umbra/render/frontend/commit/ledger.h"
#include "umbra/render/frontend/commit/views.h"
#include "umbra/render/frontend/delegate/hydra.h"
#include "umbra/render/frontend/delegate/render_settings.h"

namespace umbra::render::frontend::commit {
namespace {

using ::umbra::base::core::Error;
using ::umbra::base::core::ErrorCode;
using ::umbra::base::diagnostic::IsLogEnabled;
using ::umbra::base::diagnostic::LogComponent;
using ::umbra::base::diagnostic::LogLevel;
using ::umbra::contract::prim::ChangeSet;
using ::umbra::render::frontend::delegate::Committed;
using ::umbra::render::frontend::delegate::SyncedPrims;

// One commit. It builds the change set from the synced prims and the
// ledger, and reports the warnings.
class FrameCommit {
 public:
  FrameCommit(const CommitInputs& inputs UMBRA_LIFETIMEBOUND,
              const SyncedPrims& prims UMBRA_LIFETIMEBOUND,
              Ledger& ledger UMBRA_LIFETIMEBOUND)
      : inputs_(&inputs),
        prims_(&prims),
        ledger_(&ledger),
        warnings_(ledger.warnings),
        changes_(ledger.textures),
        textures_(ledger.textures, changes_),
        materials_(prims, ledger, changes_, textures_),
        cameras_(prims, ledger, motion_, changes_,
                 ledger.shutter == prims.shutter ? ShutterChange::kSame
                                                 : ShutterChange::kChanged) {}
  FrameCommit(const FrameCommit&) = delete;
  FrameCommit& operator=(const FrameCommit&) = delete;
  FrameCommit(FrameCommit&&) = delete;
  FrameCommit& operator=(FrameCommit&&) = delete;
  ~FrameCommit() = default;

  // Gives the render settings of `settings` and the frame parameters, and
  // commits the cameras they see through. Once every product has indexed its
  // camera, the held cameras that none indexed are removed. The frame
  // parameters are not complete: the render pass fills in what depends on
  // the product, such as the image. The description stays empty.
  std::expected<Committed, Error> CommitSettings(
      const delegate::RenderSettingsPrim& settings);

  // Adds to the change set what changed in what the frame renders: its
  // geometry, with its materials, and its lights. Reports the warnings
  // about them. Gives the error that stops the render, if any.
  std::expected<void, Error> CommitContent();

  // The change set, valid while the committer and the host copies live.
  [[nodiscard]] ChangeSet Build() const UMBRA_LIFETIMEBOUND {
    return changes_.Build(ledger_->id_counts());
  }

  // What `change_set` commits, with `settings`: see Describe.
  [[nodiscard]] std::string DescribeCommit(
      const delegate::RenderSettings& settings,
      const ChangeSet& change_set) const;

 private:
  // Counts the motion of the instancers that synced, for the warnings about
  // prims resampled or rendered without motion blur.
  void TallyInstancers();

  // What the commit was asked for. It outlives the commit.
  const CommitInputs* inputs_;
  // The prims Hydra synced. They outlive the commit.
  const SyncedPrims* prims_;
  // What the devices hold, which this commit reads and updates.
  Ledger* ledger_;
  // The warnings, deduplicated against those of earlier commits.
  Warnings warnings_;
  // The change set being built. The members below hold pointers to it and
  // to one another. So their order of declaration is their order of
  // construction.
  ChangeSetBuilder changes_;
  // The textures, which the materials and lights read.
  Textures textures_;
  // The materials, which the prototypes read.
  Materials materials_;
  // What resampling did with the motion of every prim committed.
  MotionTallies motion_;
  // The cameras the settings and products see through.
  Cameras cameras_;
  // The path of the camera the settings see through.
  std::string camera_;
};

// Fails with an invalid argument when `settings`, at `path`, have an
// invalid dicing rate.
std::expected<void, Error> CheckDicingRate(
    const delegate::RenderSettingsPrim& settings, const std::string& path) {
  if (const std::string& invalid = settings.dicing_rate().invalid;
      !invalid.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("render settings {}: {}", path, invalid)));
  }
  return {};
}

// The frame parameters that the settings give every product of the frame that
// `inputs` commits, seen through `camera` over `shutter`. Each product replaces
// its image, motion blur and depth of field
// (include/umbra/render/frontend/delegate/render_pass.h).
contract::product::FrameParameters SettingsFrame(
    const CommitInputs& inputs, const contract::product::Shutter& shutter,
    contract::prim::CameraId camera) {
  return {
      .number = inputs.number,
      .shutter = shutter,
      .camera = camera,
      .image = {},
      .image_tile_order = inputs.image_tile_order,
      .motion_blur = delegate::MotionBlur::kEnabled,
      .depth_of_field = delegate::DepthOfField::kEnabled,
      .vars = {},
  };
}

std::expected<Committed, Error> FrameCommit::CommitSettings(
    const delegate::RenderSettingsPrim& settings) {
  if (auto checked = CheckDicingRate(settings, inputs_->settings.GetString());
      !checked.has_value()) {
    return std::unexpected(std::move(checked.error()));
  }
  const pxr::SdfPath camera_path = settings.CameraPath();
  const auto camera = cameras_.Index(
      camera_path,
      std::format("render settings {}", inputs_->settings.GetString()));
  if (!camera.has_value()) {
    return std::unexpected(camera.error());
  }
  ProductConverter converter(*inputs_, cameras_);
  auto products = converter.Products(settings, *camera);
  converter.Report(warnings_);
  if (!products.has_value()) {
    return std::unexpected(products.error());
  }
  cameras_.RemoveUnseen();
  camera_ = camera_path.GetString();
  return Committed{
      .settings =
          {
              .path = inputs_->settings.GetString(),
              .camera = *camera,
              .products = std::move(*products),
          },
      .frame = SettingsFrame(*inputs_, prims_->shutter, *camera),
      .description = {},
      .changes = nullptr,
  };
}

void FrameCommit::TallyInstancers() {
  for (const auto& [path, instancer] : prims_->instancers) {
    if (instancer->IsSynced()) {
      motion_.Add(path, instancer->motion_outcome());
    }
  }
}

std::expected<void, Error> FrameCommit::CommitContent() {
  // Materials first: a prototype names its materials by their ids.
  materials_.CommitPrims();
  Lights lights(*prims_, *ledger_, motion_, textures_, changes_);
  lights.CommitAll();
  lights.RemoveGone(*prims_);
  Geometry geometry(*ledger_, motion_, materials_, changes_);
  for (const auto& [path, mesh] : prims_->meshes) {
    geometry.Commit(path, *mesh);
  }
  geometry.RemoveGone(*prims_);
  // Only now is every read of a material known.
  materials_.RemoveUnread();
  for (const auto& [path, prim] : prims_->unsupported) {
    geometry.Add(*prim);
  }
  TallyInstancers();
  cameras_.Report(warnings_);
  lights.Report(warnings_);
  geometry.Report(warnings_);
  materials_.Report(warnings_);
  motion_.Report(warnings_);
  if (auto fatal = materials_.fatal().or_else([&] { return lights.fatal(); });
      fatal.has_value()) {
    return std::unexpected(std::move(*fatal));
  }
  ReportLightLinking(*prims_, warnings_);
  return {};
}

std::string FrameCommit::DescribeCommit(
    const delegate::RenderSettings& settings,
    const ChangeSet& change_set) const {
  return Describe(settings, change_set, prims_->shutter,
                  {
                      .camera = camera_,
                      .textures = &ledger_->textures,
                      .display_color = materials_.DisplayColorId(),
                  });
}

// A commit's change set, with the committer whose arrays it views. Both
// live until every device has committed the change set.
struct HeldChanges {
  // The commit of `prims` against `ledger`, as `inputs` asks. The change
  // set is empty until the commit builds it.
  HeldChanges(const CommitInputs& inputs UMBRA_LIFETIMEBOUND,
              const SyncedPrims& prims UMBRA_LIFETIMEBOUND,
              Ledger& ledger UMBRA_LIFETIMEBOUND)
      : commit(inputs, prims, ledger) {}

  // The commit, whose arrays the change set views.
  FrameCommit commit;
  // The change set the commit built.
  ChangeSet changes;
};

}  // namespace

std::expected<Committed, Error> Commit(const CommitInputs& inputs,
                                       SyncedPrims& prims, Ledger& ledger) {
  const auto found = prims.settings.find(inputs.settings);
  if (found == prims.settings.end()) {
    return std::unexpected(
        Error(ErrorCode::kNotFound, std::format("no RenderSettings prim at {}",
                                                inputs.settings.GetString())));
  }
  const auto held = std::make_shared<HeldChanges>(inputs, prims, ledger);
  FrameCommit& commit = held->commit;
  auto committed = commit.CommitSettings(*found->second);
  if (!committed.has_value()) {
    return committed;
  }
  if (auto content = commit.CommitContent(); !content.has_value()) {
    return std::unexpected(std::move(content.error()));
  }
  held->changes = commit.Build();
  // Check before any device commits the change set. An inconsistency stops
  // the render here, rather than a device rendering the wrong prim.
  if (ledger.check != nullptr) {
    if (auto checked = ledger.check->Check(held->changes);
        !checked.has_value()) {
      return std::unexpected(std::move(checked.error()));
    }
  }
  // Only the debug log gives the description, which walks every prim added.
  if (IsLogEnabled(LogComponent::kUsd, LogLevel::kDebug)) {
    committed->description =
        commit.DescribeCommit(committed->settings, held->changes);
  }
  // Freed ids become free only now. So no id is removed and added in the
  // same change set.
  ledger.Recycle();
  ledger.shutter = prims.shutter;
  // The devices copy from the same views, each as it moves to the frame.
  // The change set is read only, and each device writes only its own
  // memory.
  committed->changes = std::shared_ptr<const ChangeSet>(held, &held->changes);
  return committed;
}

}  // namespace umbra::render::frontend::commit
