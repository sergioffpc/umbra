// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How a commit runs: the render settings first, since they decide which
// cameras the devices need, then the content of the frame, then the change
// set, handed to every device at once. The sync-then-commit model it
// belongs to is in src/delegate/hydra.h.
//
// 1. Find the RenderSettings prim the render uses, and check its dicing
//    rate.
// 2. Index the settings' camera, then convert the render products, each
//    indexing its own camera; any camera held that no settings or product
//    sees through any more is removed.
// 3. Commit the materials that synced, then the lights, then each mesh as
//    a prototype; a prototype reads its materials, made on demand for
//    umbra's own, so materials no prototype reads any more are removed only
//    after every mesh.
// 4. Report the warnings of the content, then fail on the first fatal
//    error, a material's before a light's; warn of light linking last.
// 5. Build the change set as views of the host copies, kept with the
//    committer whose arrays it views; check it, when the ledger has a
//    change set check (include/umbra/device/change_set_check.h), and
//    describe it in the debug log when that is enabled. Each device
//    commits it later, as it moves to the frame
//    (src/delegate/frame_render.h).
// 6. Recycle the ids this commit freed, for the next commit, which builds
//    its change set only once every device has committed this one, and
//    record the shutter the prims were sampled over.

#include "commit.h"

#include <pxr/usd/sdf/path.h>

#include <expected>
#include <format>
#include <memory>
#include <string>
#include <utility>

#include "commit_cameras.h"
#include "commit_description.h"
#include "commit_geometry.h"
#include "commit_lights.h"
#include "commit_materials.h"
#include "commit_products.h"
#include "commit_textures.h"
#include "commit_warnings.h"
#include "hydra.h"
#include "ledger.h"
#include "umbra/core/error.h"
#include "umbra/core/log.h"
#include "umbra/core/safety.h"
#include "umbra/delegate/render_settings.h"
#include "umbra/device/change_set.h"
#include "umbra/device/change_set_check.h"
#include "views.h"

namespace umbra::delegate::internal {
namespace {

using ::umbra::core::Error;
using ::umbra::core::ErrorCode;

// One commit: the change set it builds from the synced prims and the
// ledger, and the warnings it reports.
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

  // The render settings of `settings` and the frame parameters, with the
  // cameras they see through; the description is left empty. Once every
  // product has indexed its camera, the cameras none indexed are unseen
  // and removed. Of the frame parameters, which the render pass completes
  // for each product, only the shutter and the settings' camera are known
  // here.
  std::expected<Committed, Error> CommitSettings(
      const RenderSettingsPrim& settings);

  // Adds to the change set what changed in what the frame renders, its
  // geometry with its materials and its lights, the warnings about them
  // reported; or gives the error that stops the render.
  std::expected<void, Error> CommitContent();

  // The change set, valid while the committer and the host copies live.
  [[nodiscard]] device::ChangeSet Build() const UMBRA_LIFETIMEBOUND {
    return changes_.Build(ledger_->id_counts());
  }

  // What `change_set` commits, with `settings`: see Describe.
  [[nodiscard]] std::string DescribeCommit(
      const RenderSettings& settings,
      const device::ChangeSet& change_set) const;

 private:
  // Counts the motion of the instancers that synced, for the warnings about
  // prims resampled or rendered without motion blur.
  void TallyInstancers();

  // What the commit was asked for, and the prims Hydra synced; both
  // outlive the commit.
  const CommitInputs* inputs_;
  const SyncedPrims* prims_;
  // What the devices hold, which this commit reads and updates.
  Ledger* ledger_;
  // The warnings, deduplicated against those of earlier commits.
  Warnings warnings_;
  // The change set being built. The members below hold pointers to it, and
  // to one another, so their order of declaration is their order of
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

// An invalid argument when `settings`, at `path`, have an invalid dicing
// rate.
std::expected<void, Error> CheckDicingRate(const RenderSettingsPrim& settings,
                                           const std::string& path) {
  if (const std::string& invalid = settings.dicing_rate().invalid;
      !invalid.empty()) {
    return std::unexpected(
        Error(ErrorCode::kInvalidArgument,
              std::format("render settings {}: {}", path, invalid)));
  }
  return {};
}

std::expected<Committed, Error> FrameCommit::CommitSettings(
    const RenderSettingsPrim& settings) {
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
      .frame =
          {
              .number = inputs_->number,
              .shutter = prims_->shutter,
              .camera = *camera,
              .image = {},
              .motion_blur = MotionBlur::kEnabled,
              .depth_of_field = DepthOfField::kEnabled,
              .vars = {},
          },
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
  // Materials first: a prototype's AssignMaterials needs their ids.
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
    const RenderSettings& settings, const device::ChangeSet& change_set) const {
  return Describe(settings, change_set, prims_->shutter,
                  {
                      .camera = camera_,
                      .textures = &ledger_->textures,
                      .display_color = materials_.DisplayColorId(),
                  });
}

// A commit's change set, with the committer whose arrays it views: both
// live until every device has committed it.
struct HeldChanges {
  // The commit of `prims` against `ledger`, as `inputs` asks; its change set
  // is empty until built.
  HeldChanges(const CommitInputs& inputs UMBRA_LIFETIMEBOUND,
              const SyncedPrims& prims UMBRA_LIFETIMEBOUND,
              Ledger& ledger UMBRA_LIFETIMEBOUND)
      : commit(inputs, prims, ledger) {}

  FrameCommit commit;
  device::ChangeSet changes;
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
  // Before any device commits it: an inconsistency stops the render here,
  // rather than a device rendering the wrong prim.
  if (ledger.check != nullptr) {
    if (auto checked = ledger.check->Check(held->changes);
        !checked.has_value()) {
      return std::unexpected(std::move(checked.error()));
    }
  }
  // Only the debug log gives the description, which walks every prim added.
  if (core::IsLogEnabled(core::LogComponent::kUsd, core::LogLevel::kDebug)) {
    committed->description =
        commit.DescribeCommit(committed->settings, held->changes);
  }
  // Freed ids become free only now, so that no id is removed and added in
  // the same change set.
  ledger.Recycle();
  ledger.shutter = prims.shutter;
  // The devices copy from the same views, each as it moves to the frame:
  // the change set is read only, and each device writes only its own
  // memory.
  committed->changes =
      std::shared_ptr<const device::ChangeSet>(held, &held->changes);
  return committed;
}

}  // namespace umbra::delegate::internal
