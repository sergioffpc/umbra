// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of the warnings with which a run starts, of each product that
// `umbra denoise` cannot denoise (DenoiseWarnings in
// include/umbra/coordinator/run/products.h). Each test builds the products of
// the frames by hand. They cover:
//
// - a product of the color alone, the implicit product among them, which
//   warns;
// - a product of the color, the albedo and the normal, which does not;
// - a product without a color, which has nothing to denoise;
// - a product that several frames hold, which warns once.

#include "umbra/coordinator/run/products.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/contract/product/render_product.h"
#include "umbra/contract/product/render_vars.h"

namespace umbra::coordinator::run {
namespace {

using ::umbra::contract::product::RenderProduct;
using ::umbra::contract::product::RenderVarSource;

// The path of the RenderSettings prim of the tests.
constexpr std::string_view kSettings = "/Render/final";

// A product at `path` with one var of each of `sources`, each named after its
// source.
RenderProduct ProductOf(std::string path,
                        const std::vector<RenderVarSource>& sources) {
  RenderProduct product;
  product.path = std::move(path);
  for (const RenderVarSource source : sources) {
    const contract::product::RenderVarTraits& traits =
        contract::product::RenderVarOf(source);
    product.vars.push_back({
        .name = std::string(traits.name),
        .source = source,
        .source_name = {},
        .type = contract::product::ChannelType::kHalf,
        .channels = traits.channels,
    });
  }
  return product;
}

// A product of the color alone warns, and names what it lacks. So does the
// implicit product, whose path is that of its settings.
TEST(DenoiseWarningsTest, AProductOfTheColorAloneWarns) {
  const std::vector<std::vector<RenderProduct>> frames = {{
      ProductOf("/Render/beauty", {RenderVarSource::kColor}),
      ProductOf(std::string(kSettings), {RenderVarSource::kColor}),
  }};
  EXPECT_EQ(DenoiseWarnings(frames, kSettings),
            (std::vector<std::string>{
                "render product /Render/beauty lacks the albedo and the "
                "normal, so umbra denoise cannot denoise it",
                "the implicit product of render settings /Render/final lacks "
                "the albedo and the normal, so umbra denoise cannot denoise "
                "it",
            }));
}

// A product that lacks one of the albedo and the normal names that one.
TEST(DenoiseWarningsTest, AWarningNamesWhatTheProductLacks) {
  const std::vector<std::vector<RenderProduct>> frames = {{
      ProductOf("/Render/no_normal",
                {RenderVarSource::kColor, RenderVarSource::kAlbedo}),
      ProductOf("/Render/no_albedo",
                {RenderVarSource::kColor, RenderVarSource::kNormal}),
  }};
  EXPECT_EQ(DenoiseWarnings(frames, kSettings),
            (std::vector<std::string>{
                "render product /Render/no_normal lacks the normal, so umbra "
                "denoise cannot denoise it",
                "render product /Render/no_albedo lacks the albedo, so umbra "
                "denoise cannot denoise it",
            }));
}

// A product of the color, the albedo and the normal can be denoised, and a
// product without a color has nothing to denoise. Neither warns.
TEST(DenoiseWarningsTest, ADenoisableProductAndOneWithoutAColorDoNotWarn) {
  const std::vector<std::vector<RenderProduct>> frames = {{
      ProductOf("/Render/beauty",
                {RenderVarSource::kColor, RenderVarSource::kAlbedo,
                 RenderVarSource::kNormal}),
      ProductOf("/Render/depth", {RenderVarSource::kDepth}),
  }};
  EXPECT_TRUE(DenoiseWarnings(frames, kSettings).empty());
}

// A product that three frames hold warns once.
TEST(DenoiseWarningsTest, AProductOfSeveralFramesWarnsOnce) {
  const std::vector<RenderProduct> frame = {
      ProductOf("/Render/beauty", {RenderVarSource::kColor}),
  };
  const std::vector<std::vector<RenderProduct>> frames = {frame, frame, frame};
  EXPECT_EQ(DenoiseWarnings(frames, kSettings).size(), 1U);
}

}  // namespace
}  // namespace umbra::coordinator::run
