// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the Alembic files umbra reads, through OpenUSD's usdAbc file
// format plugin, which turns an Alembic archive into a layer: the plugin is
// registered, and a checked-in .abc, data/animated.abc, opens as a stage of
// its own and as a layer that a .usda references, its transform and its
// points animated over the time codes the source data/animated.usda gives.
// Without the plugin no file format reads .abc, and every test here fails.
//
// Alembic stores time in seconds and USD in time codes: usdAbc maps one to
// the other at the archive's time codes per second, 24 here, so the
// archive's samples at 1/24, 2/24 and 3/24 s are time codes 1, 2 and 3.

#include <gtest/gtest.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <unistd.h>

#include <filesystem>
#include <format>
#include <string>

#include "umbra/ext/usd/stage.h"

// Defined when ThreadSanitizer instruments the build, as in
// render_settings_test.cc: OpenUSD's work then runs on one thread.
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#include <pxr/base/work/threadLimits.h>
#define UMBRA_ALEMBIC_TEST_UNDER_TSAN
#endif
#endif

namespace umbra::ext::usd {
namespace {

namespace pxr = PXR_NS;

// The checked-in archive, written from data/animated.usda by usdAbc.
const std::filesystem::path kArchive =
    std::filesystem::path(UMBRA_TEST_DATA_DIR) / "animated.abc";

class AlembicTest : public testing::Test {
 protected:
  void SetUp() override {
#ifdef UMBRA_ALEMBIC_TEST_UNDER_TSAN
    // Before OpenUSD's first parallel work, which loads its plugins.
    static const bool kOneThread = [] {
      pxr::WorkSetConcurrencyLimit(1);
      return true;
    }();
    static_cast<void>(kOneThread);
#endif
  }

  // The stage of the file at `path`, opened as umbra opens a scene; fails
  // the test when it does not open.
  static pxr::UsdStageRefPtr Open(const std::filesystem::path& path) {
    auto stage = OpenStage(path.string());
    EXPECT_TRUE(stage.has_value())
        << path << ": " << (stage ? "" : stage.error().message());
    return stage.value_or(nullptr);
  }

  // The x of the translation of `prim`'s local transform at `time`.
  static double TranslationXAt(const pxr::UsdPrim& prim, double time) {
    pxr::GfMatrix4d local(1.0);
    bool resets_xform_stack = false;
    EXPECT_TRUE(pxr::UsdGeomXformable(prim).GetLocalTransformation(
        &local, &resets_xform_stack, pxr::UsdTimeCode(time)));
    return local.ExtractTranslation()[0];
  }

  // The y of the mesh `prim`'s third point at `time`.
  static float ThirdPointYAt(const pxr::UsdPrim& prim, double time) {
    pxr::VtArray<pxr::GfVec3f> points;
    EXPECT_TRUE(pxr::UsdGeomMesh(prim).GetPointsAttr().Get(
        &points, pxr::UsdTimeCode(time)));
    EXPECT_EQ(points.size(), 4U);
    return points.size() == 4 ? points[2][1] : 0.0F;
  }

  // Expects `stage` to hold the archive's prims under `root`, animated as
  // data/animated.usda authors them.
  static void ExpectAnimatedRig(const pxr::UsdStage& stage,
                                const std::string& root) {
    const pxr::UsdPrim rig =
        stage.GetPrimAtPath(pxr::SdfPath(std::format("{}/rig", root)));
    ASSERT_TRUE(rig.IsValid()) << root << "/rig";
    EXPECT_TRUE(rig.IsA<pxr::UsdGeomXformable>());
    const pxr::UsdPrim sheet =
        stage.GetPrimAtPath(pxr::SdfPath(std::format("{}/rig/sheet", root)));
    ASSERT_TRUE(sheet.IsValid()) << root << "/rig/sheet";
    ASSERT_TRUE(sheet.IsA<pxr::UsdGeomMesh>());

    EXPECT_NEAR(TranslationXAt(rig, 1.0), -0.5, 1e-6);
    EXPECT_NEAR(TranslationXAt(rig, 2.0), 0.0, 1e-6);
    EXPECT_NEAR(TranslationXAt(rig, 3.0), 0.5, 1e-6);
    EXPECT_NEAR(ThirdPointYAt(sheet, 1.0), 1.0F, 1e-6F);
    EXPECT_NEAR(ThirdPointYAt(sheet, 2.0), 1.25F, 1e-6F);
    EXPECT_NEAR(ThirdPointYAt(sheet, 3.0), 1.5F, 1e-6F);
  }
};

TEST_F(AlembicTest, AFileFormatReadsAbcFiles) {
  EXPECT_TRUE(pxr::SdfFileFormat::FindByExtension("abc"))
      << "OpenUSD has no usdAbc plugin";
}

TEST_F(AlembicTest, OpensAsAStage) {
  const pxr::UsdStageRefPtr stage = Open(kArchive);
  ASSERT_TRUE(stage);
  EXPECT_EQ(stage->GetDefaultPrim().GetPath().GetString(), "/World");
  EXPECT_EQ(stage->GetStartTimeCode(), 1.0);
  EXPECT_EQ(stage->GetEndTimeCode(), 3.0);
  EXPECT_EQ(stage->GetTimeCodesPerSecond(), 24.0);
  ExpectAnimatedRig(*stage, "/World");
}

TEST_F(AlembicTest, OpensAsALayerAUsdaReferences) {
  const auto* info = testing::UnitTest::GetInstance()->current_test_info();
  const std::filesystem::path directory =
      std::filesystem::temp_directory_path() /
      std::format("umbra-alembic-{}-{}", getpid(), info->name());
  std::filesystem::create_directories(directory);
  const std::filesystem::path scene = directory / "scene.usda";
  {
    const pxr::SdfLayerRefPtr layer = pxr::SdfLayer::CreateNew(scene.string());
    ASSERT_TRUE(layer);
    ASSERT_TRUE(layer->ImportFromString(std::format(
        R"usda(#usda 1.0
(
    startTimeCode = 1
    endTimeCode = 3
)

def Xform "Shot"
{{
    def "geometry" (references = @{}@) {{}}
}}
)usda",
        kArchive.string())));
    ASSERT_TRUE(layer->Save());
  }

  const pxr::UsdStageRefPtr stage = Open(scene);
  ASSERT_TRUE(stage);
  ExpectAnimatedRig(*stage, "/Shot/geometry");
  std::filesystem::remove_all(directory);
}

}  // namespace
}  // namespace umbra::ext::usd
