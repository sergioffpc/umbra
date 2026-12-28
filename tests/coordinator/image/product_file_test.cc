// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests the image file of a product (include/umbra/coordinator/image/
// product_file.h). Its header's umbra:passes is the fewest passes that a pixel
// of the image holds, from the passes of each zone of its film
// (include/umbra/contract/film/zone_passes.h). An image whose pixels differ in
// passes, one of them holding none, is written, and its header holds 0.

#include "umbra/coordinator/image/product_file.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "umbra/base/math/spaces.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/base/quantity/quantity.h"
#include "umbra/base/quantity/time_code.h"
#include "umbra/contract/film/pass_ranges.h"
#include "umbra/contract/film/zone_passes.h"
#include "umbra/contract/product/image.h"
#include "umbra/contract/product/image_tiles.h"
#include "umbra/contract/product/render_product.h"

namespace umbra::coordinator::image {
namespace {

// A product of 20 × 1 pixels: two image tiles of 16 × 16 side by side, the
// second holding the last 4 pixels. Its one var is a depth.
contract::product::RenderProduct TwoImageTiles(std::string file) {
  contract::product::RenderProduct product;
  product.file = std::move(file);
  product.resolution = {20, 1};
  product.window = {
      .first = base::math::Point2i<base::math::Raster>(0, 0),
      .end = base::math::Point2i<base::math::Raster>(20, 1),
  };
  product.samples_per_pixel = base::quantity::SampleCount(8);
  product.vars.push_back({
      .name = "depth",
      .source = contract::product::RenderVarSource::kDepth,
      .source_name = "depth",
      .type = contract::product::ChannelType::kFloat,
      .channels = base::quantity::ChannelCount(1),
  });
  return product;
}

// The film of the product holds 4 passes in its first image tile, and none in
// its second. Its pixels hold 0 passes at least, so the image is written with
// umbra:passes 0. Once the second image tile holds 2 passes, the image holds 2.
TEST(ProductFileTest, AnImageOfAPixelOfNoPassHoldsZeroPasses) {
  const std::filesystem::path file =
      std::filesystem::path(::testing::TempDir()) /
      std::format("umbra_product_file_{}.exr",
                  ::testing::UnitTest::GetInstance()->random_seed());
  const contract::product::RenderProduct product = TwoImageTiles(file.string());
  const contract::product::Zone image =
      contract::product::WholeImageOf(product.window);
  ASSERT_EQ(image.size(), base::quantity::ImageTileCount(2));
  const contract::product::Zone first{
      .first = base::quantity::ImageTileIndex(0),
      .end = base::quantity::ImageTileIndex(1),
  };
  const contract::product::Zone second{
      .first = base::quantity::ImageTileIndex(1),
      .end = base::quantity::ImageTileIndex(2),
  };
  contract::film::ZonePasses folded(first,
                                    contract::film::PassRanges{{
                                        .first = base::quantity::PassIndex(0),
                                        .end = base::quantity::PassIndex(4),
                                    }});
  // The pixels of the first image tile hold a depth, those of the second none.
  std::vector<float> depth(20, 0.0F);
  for (std::size_t pixel = 0; pixel < 16; ++pixel) {
    depth.at(pixel) = 2.0F;
  }
  contract::product::RenderedProduct rendered{
      .product = &product,
      .vars = {{.var = &product.vars.front(), .pixels = depth}},
      .passes = contract::film::LeastPasses(folded, image),
  };

  ASSERT_TRUE(WriteProduct(rendered, std::nullopt,
                           base::quantity::TimeCodesPerSecond(24.0))
                  .has_value());
  EXPECT_EQ(PassesInFile(file.string()), base::quantity::PassCount(0));

  folded.Add(second, contract::film::PassRanges{{
                         .first = base::quantity::PassIndex(0),
                         .end = base::quantity::PassIndex(2),
                     }});
  rendered.passes = contract::film::LeastPasses(folded, image);
  ASSERT_TRUE(WriteProduct(rendered, std::nullopt,
                           base::quantity::TimeCodesPerSecond(24.0))
                  .has_value());
  EXPECT_EQ(PassesInFile(file.string()), base::quantity::PassCount(2));
  std::filesystem::remove(file);
}

}  // namespace
}  // namespace umbra::coordinator::image
