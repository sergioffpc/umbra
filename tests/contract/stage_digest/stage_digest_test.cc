// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a process computes its stage identity
// (include/umbra/contract/stage_digest/stage_digest.h). The digests are of the
// contents, wherever a content comes from, so the same content always gives
// the same digest. A layer that cannot be read is an error, and the process
// always has a color configuration to digest.

#include "umbra/contract/stage_digest/stage_digest.h"

#include <gtest/gtest.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <system_error>

#include "umbra/base/core/error.h"
#include "umbra/contract/stage_identity/stage_identity.h"

namespace umbra::contract::stage_digest {
namespace {

using ::umbra::contract::stage_identity::LayerSource;

// A directory of the test's own. Its destructor removes it with everything
// in it.
class ScratchDirectory {
 public:
  // Creates the directory under the system's temporary directory. Its name
  // holds the process's ID and this object's address, so no two live
  // directories share it, even in tests that run at once.
  ScratchDirectory()
      : path_(std::filesystem::temp_directory_path() /
              std::format("umbra-stage-digest-{}-{}", ::getpid(),
                          reinterpret_cast<std::uintptr_t>(this))) {
    std::filesystem::create_directories(path_);
  }
  ScratchDirectory(const ScratchDirectory&) = delete;
  ScratchDirectory& operator=(const ScratchDirectory&) = delete;
  ScratchDirectory(ScratchDirectory&&) = delete;
  ScratchDirectory& operator=(ScratchDirectory&&) = delete;
  ~ScratchDirectory() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }

  // See path_.
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  // The directory's absolute path.
  std::filesystem::path path_;
};

// A layer's digest depends only on its bytes, whether they come from a file or
// from the layer's text. Here a file and a text of the same bytes give the same
// 40 hexadecimal digits.
TEST(StageDigestTest, DigestsALayerByItsFileOrItsText) {
  const ScratchDirectory scratch;
  const std::filesystem::path file = scratch.path() / "shot.usda";
  std::ofstream(file) << "#usda 1.0\n";
  const std::array<LayerSource, 2> layers = {{
      {.identifier = file.string(), .file = file.string(), .text = {}},
      {.identifier = "anon:session", .file = {}, .text = "#usda 1.0\n"},
  }};

  const auto digests = DigestLayers(layers);

  ASSERT_TRUE(digests.has_value()) << digests.error().message();
  ASSERT_EQ(digests->size(), 2U);
  EXPECT_EQ(digests->at(0).identifier, file.string());
  EXPECT_EQ(digests->at(1).identifier, "anon:session");
  // The same bytes, whether read from the file or held as text.
  EXPECT_EQ(digests->at(0).sha1, digests->at(1).sha1);
  EXPECT_EQ(digests->at(0).sha1.size(), 40U);
}

// Digesting fails when a layer's file cannot be read. Here the file is
// missing.
TEST(StageDigestTest, DigestingALayerThatCannotBeReadFails) {
  const ScratchDirectory scratch;
  const std::string missing = (scratch.path() / "gone.usda").string();
  const std::array<LayerSource, 1> layers = {
      {{.identifier = missing, .file = missing, .text = {}}},
  };

  EXPECT_FALSE(DigestLayers(layers).has_value());
}

// The process always has a color configuration: a source to name it, and
// a SHA-1 of 40 hexadecimal digits.
TEST(StageDigestTest, ThisProcessHasAColorConfiguration) {
  const auto config = ThisColorConfig();

  ASSERT_TRUE(config.has_value()) << config.error().message();
  EXPECT_FALSE(config->source.empty());
  EXPECT_EQ(config->sha1.size(), 40U);
}

// An identity holds the digest of each layer, in their order, and the process's
// color configuration. Here a stage of one layer held as text.
TEST(StageDigestTest, AnIdentityHoldsTheLayersAndTheColorConfiguration) {
  const std::array<LayerSource, 1> layers = {
      {{.identifier = "anon:root", .file = {}, .text = "#usda 1.0\n"}},
  };

  const auto identity = IdentityOf(layers);

  ASSERT_TRUE(identity.has_value()) << identity.error().message();
  EXPECT_EQ(identity->layers, DigestLayers(layers).value());
  EXPECT_EQ(identity->color_config, ThisColorConfig().value());
}

}  // namespace
}  // namespace umbra::contract::stage_digest
