// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The files a run writes for its render products, read back: umbra render
// runs as a process on a stage of two products, and the test opens what it
// wrote in the run directory
// (docs/adr/0030-a-run-writes-into-its-own-directory.md).
//
// A render product is an OpenEXR file of its own: its display window is the
// product's resolution, its data window the pixels it renders, the pixels
// whose centers lie in its dataWindowNDC, and each render var a layer of
// channels in the format its dataType asks (apps/umbra/product_file.h,
// include/umbra/device/image.h). Its name is its productName, relative to the
// run directory, with its frame token expanded for each frame
// (src/delegate/outputs.h). The two products of the stage,
// render_products_scene.usda, differ in each of these, so a file that took
// another product's resolution, window or vars, or a frame that wrote over
// another's file, shows: beauty takes the settings' 48 × 32 pixels whole,
// with color and a float depth; crop, of 40 × 30, holds only the middle half
// of its top half, with a float normal, the albedo and the color.
//
// OpenEXR keeps a file's channels sorted by name
// (include/umbra/ext/oiio/oiio.h), so the file holds its vars' layers sorted by
// name, not in the product's order: crop's normal, albedo and color are read
// back as albedo, color and normal. OpenImageIO reads a layer's color
// channels back as R, G, B and A, which the file stores sorted too, as A, B, G
// and R; each channel keeps its own format, half or float.
//
// The expected windows are worked out by hand from the dataWindowNDC, with
// NDC's y up and the file's rows down: crop's x from 0.25 to 0.75 of 40
// columns takes the columns whose centers, x + ½, lie in [10, 30], 10 to
// 29; its y from 0.5 to 1 takes the top 15 of its 30 rows.

#include <OpenImageIO/imageio.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <memory>
#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "umbra/ext/oiio/oiio.h"

// Defined when ThreadSanitizer instruments the build, under which umbra runs
// OpenUSD's work on one thread (see UmbraCommand).
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#define UMBRA_RENDER_PRODUCTS_UNDER_TSAN
#endif
#endif

namespace umbra::umbra {
namespace {

// The frames the test renders: two, so that each product's frame token
// expands to a file per frame.
constexpr int kFirstFrame = 7;
constexpr int kLastFrame = 8;

// A channel of a product's file: its full name ("color.R") and whether it
// is stored as a half float, else as a 32-bit float.
struct Channel {
  // As the file names it, "<var>.<component>".
  std::string name;
  // The format its dataType asks: half unless it authors a float type.
  ext::oiio::ChannelFormat format = ext::oiio::ChannelFormat::kHalf;

  friend bool operator==(const Channel&, const Channel&) = default;
};

// GoogleTest's view of a channel in a failure.
void PrintTo(const Channel& channel, std::ostream* out) {
  *out << channel.name
       << (channel.format == ext::oiio::ChannelFormat::kHalf ? " (half)"
                                                             : " (float)");
}

// What a product's file holds, as the stage authors it.
struct ExpectedFile {
  // Its path in the run directory, its frame token expanded.
  std::string name;
  // The display window's size, width then height: the product's
  // resolution.
  std::array<std::int32_t, 2> resolution{};
  // The data window: its top left pixel, and its width and height.
  std::array<std::int32_t, 2> data_origin{};
  std::array<std::int32_t, 2> data_size{};
  // Every channel, its layers sorted by name.
  std::vector<Channel> channels;
};

// The channels of color, RGBA, half.
std::vector<Channel> ColorChannels() {
  using ext::oiio::ChannelFormat;
  return {{"color.R", ChannelFormat::kHalf},
          {"color.G", ChannelFormat::kHalf},
          {"color.B", ChannelFormat::kHalf},
          {"color.A", ChannelFormat::kHalf}};
}

// The files the frame `frame` writes, one per product.
std::vector<ExpectedFile> ExpectedFiles(int frame) {
  using ext::oiio::ChannelFormat;
  std::vector<Channel> beauty = ColorChannels();
  beauty.push_back({"depth.Z", ChannelFormat::kFloat});
  // Authored normal, albedo, color; stored albedo, color, normal.
  std::vector<Channel> crop = {{"albedo.R", ChannelFormat::kHalf},
                               {"albedo.G", ChannelFormat::kHalf},
                               {"albedo.B", ChannelFormat::kHalf}};
  for (Channel& channel : ColorChannels()) {
    crop.push_back(std::move(channel));
  }
  crop.push_back({"normal.X", ChannelFormat::kFloat});
  crop.push_back({"normal.Y", ChannelFormat::kFloat});
  crop.push_back({"normal.Z", ChannelFormat::kFloat});
  return {
      {
          .name = std::format("beauty.{:04}.exr", frame),
          .resolution = {48, 32},
          .data_origin = {0, 0},
          .data_size = {48, 32},
          .channels = std::move(beauty),
      },
      {
          .name = std::format("crops/crop.{}.exr", frame),
          .resolution = {40, 30},
          .data_origin = {10, 0},
          .data_size = {20, 15},
          .channels = std::move(crop),
      },
  };
}

// The text of the file at `path`, empty when it cannot be read.
std::string ReadFile(const std::filesystem::path& path) {
  const std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return std::move(text).str();
}

// The command that starts umbra: its binary. Under ThreadSanitizer, env(1)
// starts it with PXR_WORK_THREAD_LIMIT=1, so that OpenUSD's work runs on one
// thread, as tests/delegate/stage_render.cc limits it: OpenUSD's parallel
// loops run on oneTBB through oneTBB's headers inlined into its libraries,
// which are not instrumented, so TSan does not see the waits that order its
// tasks and reports races between them. The devices keep their own threads.
std::vector<std::string> UmbraCommand() {
#ifdef UMBRA_RENDER_PRODUCTS_UNDER_TSAN
  return {"/usr/bin/env", "PXR_WORK_THREAD_LIMIT=1", UMBRA_TEST_BINARY};
#else
  return {UMBRA_TEST_BINARY};
#endif
}

// Runs umbra with `args`, its stdout to /dev/null and its stderr into
// `log`, and waits for it. Gives its exit status, or -1 when it cannot
// start or does not exit normally.
int RunUmbra(std::vector<std::string> args, const std::filesystem::path& log) {
  const std::vector<std::string> command = UmbraCommand();
  args.insert(args.begin(), command.begin(), command.end());
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (std::string& arg : args) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions{};
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null",
                                   O_WRONLY, 0);
  posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, log.c_str(),
                                   O_WRONLY | O_CREAT | O_TRUNC, 0644);
  pid_t pid = 0;
  // Its environment is the test's.
  const int spawned =
      posix_spawn(&pid, argv.front(), &actions, nullptr, argv.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (spawned != 0) {
    ADD_FAILURE() << "cannot start " << args.front() << ": "
                  << std::generic_category().message(spawned);
    return -1;
  }
  int status = 0;
  if (waitpid(pid, &status, 0) != pid) {
    return -1;
  }
  // NOLINTNEXTLINE(misc-include-cleaner): <sys/wait.h> defines it.
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// The channels of the OpenEXR file `file`, in the order OpenImageIO reads
// them, each with the format it is stored in.
std::vector<Channel> ChannelsOf(const std::filesystem::path& file) {
  std::vector<Channel> channels;
  const std::unique_ptr<OIIO::ImageInput> input =
      OIIO::ImageInput::open(file.string());
  if (input == nullptr) {
    ADD_FAILURE() << "cannot open " << file << ": " << OIIO::geterror();
    return channels;
  }
  const OIIO::ImageSpec& spec = input->spec();
  for (int index = 0; index < spec.nchannels; ++index) {
    channels.push_back({
        .name = spec.channel_name(index),
        .format = spec.channelformat(index) == OIIO::TypeDesc::HALF
                      ? ext::oiio::ChannelFormat::kHalf
                      : ext::oiio::ChannelFormat::kFloat,
    });
  }
  return channels;
}

// A run of the stage into a root of its own, removed with the test.
class RenderProductsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_TRUE(ext::oiio::Initialize().has_value());
    // One thread, as in checkpoint_test.cc: OpenImageIO's pool synchronizes
    // inside its library, which ThreadSanitizer does not instrument.
    OIIO::attribute("threads", 1);
    root_ = std::filesystem::path(::testing::TempDir()) /
            std::format("umbra-render-products-test-{}", getpid());
    std::filesystem::remove_all(root_);
    std::filesystem::create_directories(root_);
  }
  void TearDown() override { std::filesystem::remove_all(root_); }

  // The directory runs write under, given as --root.
  [[nodiscard]] const std::filesystem::path& root() const { return root_; }

 private:
  std::filesystem::path root_;
};

// Each product's file is where its productName says in the run directory,
// one per frame, with its own windows and its vars as channels, each in its
// format; nothing else is written.
TEST_F(RenderProductsTest, EachProductWritesItsFileWithItsWindowsAndVars) {
  const std::filesystem::path log = root() / "umbra.log";
  ASSERT_EQ(RunUmbra(
                {
                    "render",
                    "--devices=cpu0",
                    std::format("--frames={}..{}", kFirstFrame, kLastFrame),
                    std::format("--root={}", (root() / "runs").string()),
                    "--no-checkpoint",
                    UMBRA_TEST_SCENE,
                },
                log),
            0)
      << ReadFile(log);
  // <root>/<scene>/<settings>/.
  const std::filesystem::path run =
      root() / "runs" / "render_products_scene" / "settings";

  std::set<std::string> expected_names;
  for (int frame = kFirstFrame; frame <= kLastFrame; ++frame) {
    for (const ExpectedFile& expected : ExpectedFiles(frame)) {
      SCOPED_TRACE(expected.name);
      expected_names.insert(expected.name);
      const std::filesystem::path file = run / expected.name;
      const auto header = ext::oiio::ReadExrHeader(file.string());
      ASSERT_TRUE(header.has_value()) << header.error().message();
      EXPECT_EQ(header->display_origin, (std::array<std::int32_t, 2>{0, 0}));
      EXPECT_EQ(header->display_size, expected.resolution);
      EXPECT_EQ(header->data_origin, expected.data_origin);
      EXPECT_EQ(header->data_size, expected.data_size);
      EXPECT_EQ(header->frame, frame);
      EXPECT_EQ(ChannelsOf(file), expected.channels);

      // The pixels fill the data window alone, every one rendered: none is
      // NaN. A depth may be infinite, where a ray meets nothing
      // (include/umbra/device/film.h).
      const auto parts = ext::oiio::ReadMultipartExr(file.string());
      ASSERT_TRUE(parts.has_value()) << parts.error().message();
      ASSERT_EQ(parts->size(), 1U);
      const std::vector<float>& pixels = parts->front().pixels;
      EXPECT_EQ(pixels.size(),
                static_cast<std::size_t>(expected.data_size.at(0)) *
                    static_cast<std::size_t>(expected.data_size.at(1)) *
                    expected.channels.size());
      for (const float value : pixels) {
        ASSERT_FALSE(std::isnan(value));
      }
    }
  }

  // The run directory holds those files and no other.
  std::set<std::string> written;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(run)) {
    if (entry.is_regular_file()) {
      written.insert(entry.path().lexically_relative(run).string());
    }
  }
  EXPECT_EQ(written, expected_names);
}

}  // namespace
}  // namespace umbra::umbra
