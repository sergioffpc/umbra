// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// End-to-end tests of the umbra executable (apps/umbra/). Each test runs
// umbra as a user does, in processes of its own. Each renders a small stage
// that the test writes. Two setups run:
//
// - `umbra render` on one machine, which forks a render node of its own.
// - A coordinator node with two render nodes, `umbra join`. The render nodes
//   find the coordinator node by mDNS and join it over TCP on the machine's
//   loopback.
//
// Two renders of one stage give the same images, up to the rounding of the
// films' merges. That holds however the render nodes share the passes. A
// pass computes the same on any CPU device and in any process. A film is a
// running mean weighted by its counts. A render that is suspended and then
// resumed gives the same images too. Its checkpoint keeps its frame in
// progress.
//
// A terminal sends its signals to its whole foreground process group. That
// group holds the render node of the fork too. So each run here has a
// process group of its own, and the test signals the group, as a terminal
// does. The render node ignores the signals, so its coordinator node alone
// decides. A render node that did not ignore them would be lost to its
// coordinator node, and the coordinator node would say so.
//
// apps/umbra glues the modules together. tests/umbra/ and tests/cpu_check/
// test the parts it owns beyond the glue. These tests check the glue
// itself against the binary: the fork, the signals and the command line
// (CONTRIBUTING.md, Testing policy). The build gives the binary's path as
// UMBRA_EXECUTABLE. Every process inherits the environment that umbra
// requires, which CTest sets.

#include <arpa/inet.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>  // NOLINT(modernize-deprecated-headers): POSIX's kill.
#include <spawn.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/build.h"

// Defined when ThreadSanitizer (TSan) instruments the build. OpenUSD
// registers its plugins on oneTBB. The OpenUSD libraries are not
// instrumented, so TSan cannot see that synchronization. Under TSan, every
// umbra here runs OpenUSD's work on one thread.
// tests/base/bridge/usd/render_settings_test.cc does the same in its own
// process.
#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#define UMBRA_END_TO_END_TEST_UNDER_TSAN
#endif
#endif

namespace umbra::end_to_end {
namespace {

// The longest a process of a test may take before the test gives up on it.
constexpr std::chrono::seconds kPatience{240};

// How often a test looks at what it waits for.
constexpr std::chrono::milliseconds kPoll{20};

// A stage of one render product, of floats. So the product's file holds the
// floats that the films folded. A spherical lamp lights a sphere, and a
// perspective camera sees it. Each pixel's samples differ, above all at the
// sphere's edges, so every pass counts. The sphere moves over the frames.
// The product's file name holds the frame, so each frame is an image of its
// own. StageOf fills in `{frames}`, `{resolution}` and `{samples}`.
constexpr std::string_view kStage = R"(#usda 1.0
(
    defaultPrim = "World"
    metersPerUnit = 1
    upAxis = "Y"
    startTimeCode = 1
    endTimeCode = {frames}
    renderSettingsPrimPath = "/Render/final"
)

def Xform "World"
{
    def Camera "camera"
    {
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 24
        float2 clippingRange = (0.1, 1000)
        double3 xformOp:translate = (0, 0, 4)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def Sphere "ball"
    {
        double radius = 1
        color3f[] primvars:displayColor = [(0.8, 0.5, 0.2)]
        double3 xformOp:translate.timeSamples = {1: (-0.5, 0, 0), 100: (0.5, 0, 0)}
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }

    def SphereLight "lamp"
    {
        float inputs:radius = 0.5
        float inputs:intensity = 100
        double3 xformOp:translate = (2, 2, 5)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }
}

def Scope "Render"
{
    def RenderSettings "final"
    {
        rel camera = </World/camera>
        int2 resolution = ({resolution})
        int umbra:samplesPerPixel = {samples}
        rel products = </Render/beauty>
    }

    def RenderProduct "beauty"
    {
        token productName = "beauty.$F4.exr"
        rel orderedVars = [</Render/color>, </Render/depth>]
    }

    def RenderVar "color"
    {
        uniform string sourceName = "color"
        uniform token dataType = "color4f"
    }

    def RenderVar "depth"
    {
        uniform string sourceName = "depth"
        uniform token dataType = "float"
    }
}
)";

// The stage of kStage with `frames` frames of `width` × `height` pixels,
// and `samples` samples per pixel.
std::string StageOf(int frames, int width, int height, int samples) {
  std::string stage(kStage);
  const auto fill = [&stage](std::string_view field, const std::string& with) {
    stage.replace(stage.find(field), field.size(), with);
  };
  fill("{frames}", std::to_string(frames));
  fill("{resolution}", std::format("{}, {}", width, height));
  fill("{samples}", std::to_string(samples));
  return stage;
}

// How a process of umbra ended, and what it wrote on stderr.
struct Ended {
  // The exit status, or 128 plus the signal that ended the process.
  int status = -1;
  // What the process wrote on stderr.
  std::string errors;
};

// The contents of the file at `path`. Empty when the file cannot be read.
std::string Contents(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::stringstream contents;
  contents << file.rdbuf();
  return contents.str();
}

// A process of umbra, in a process group of its own. Its stderr goes to a
// file, and its stdout to another file when one is given. The destructor
// kills the process and its group if the test ends first.
class Umbra {
 public:
  // Starts umbra with `arguments`. Its stderr goes to `errors`, and its
  // stdout to `output` unless `output` is empty.
  Umbra(std::vector<std::string> arguments, std::filesystem::path errors,
        const std::filesystem::path& output = {})
      : errors_(std::move(errors)) {
    std::vector<char*> argv;
    std::string program = UMBRA_EXECUTABLE;
    argv.push_back(program.data());
    for (std::string& argument : arguments) {
      argv.push_back(argument.data());
    }
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, errors_.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (!output.empty()) {
      posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, output.c_str(),
                                       O_WRONLY | O_CREAT | O_TRUNC, 0644);
    }
    posix_spawnattr_t attributes;
    posix_spawnattr_init(&attributes);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attributes, 0);
    if (posix_spawn(&pid_, argv.front(), &actions, &attributes, argv.data(),
                    environ) != 0) {
      ADD_FAILURE() << "cannot start " << program;
      pid_ = -1;
    }
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
  }
  Umbra(const Umbra&) = delete;
  Umbra& operator=(const Umbra&) = delete;
  Umbra(Umbra&&) = delete;
  Umbra& operator=(Umbra&&) = delete;
  // Kills the process's group, if it still runs.
  ~Umbra() {
    if (pid_ > 0) {
      kill(-pid_, SIGKILL);
      waitpid(pid_, nullptr, 0);
    }
  }

  // Sends `signal` to the process's group, as a terminal does.
  void Signal(int signal) const { kill(-pid_, signal); }

  // Whether the process writes `text` on its stderr within kPatience. It
  // looks every millisecond, so a test can signal the process as soon as
  // the text is there.
  [[nodiscard]] bool HasWritten(std::string_view text) const {
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (!Contents(errors_).contains(text)) {
      if (std::chrono::steady_clock::now() > deadline) {
        return false;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }

  // Waits at most kPatience for the process to end, and returns how it
  // ended. Kills the process when it takes longer.
  Ended Wait() {
    Ended ended;
    const auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (pid_ > 0) {
      int status = 0;
      const pid_t done = waitpid(pid_, &status, WNOHANG);
      if (done == pid_) {
        ended.status =
            WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        pid_ = -1;
        break;
      }
      if (std::chrono::steady_clock::now() > deadline) {
        ADD_FAILURE() << "umbra took longer than " << kPatience.count()
                      << " s; killed";
        kill(-pid_, SIGKILL);
        waitpid(pid_, nullptr, 0);
        pid_ = -1;
        break;
      }
      std::this_thread::sleep_for(kPoll);
    }
    ended.errors = Contents(errors_);
    return ended;
  }

 private:
  std::filesystem::path errors_;
  pid_t pid_ = -1;
};

// Waits at most kPatience until `path` exists. Returns whether it does.
bool AwaitFile(const std::filesystem::path& path) {
  const auto deadline = std::chrono::steady_clock::now() + kPatience;
  while (!std::filesystem::exists(path)) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    std::this_thread::sleep_for(kPoll);
  }
  return true;
}

// The name of a network interface for mDNS: one with IPv4 multicast, other
// than the loopback. UMBRA_TEST_INTERFACE names it when it is set. Returns
// none when the machine has no such interface.
std::optional<std::string> MulticastInterface() {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): read before any thread.
  if (const char* given = std::getenv("UMBRA_TEST_INTERFACE")) {
    return std::string(given);
  }
  ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0) {
    return std::nullopt;
  }
  std::optional<std::string> found;
  constexpr unsigned kNeeded = IFF_UP | IFF_MULTICAST;
  for (const ifaddrs* entry = interfaces; entry != nullptr && !found;
       entry = entry->ifa_next) {
    if (entry->ifa_addr != nullptr && entry->ifa_addr->sa_family == AF_INET &&
        (entry->ifa_flags & kNeeded) == kNeeded &&
        (entry->ifa_flags & IFF_LOOPBACK) == 0U) {
      found = entry->ifa_name;
    }
  }
  freeifaddrs(interfaces);
  return found;
}

// The floats of every channel of the render var `var`, read back from
// `file`. Empty when the file cannot be read.
std::vector<float> VarOf(const std::filesystem::path& file,
                         std::string_view var) {
  const auto parts = base::bridge::oiio::ReadMultipartExr(file.string());
  EXPECT_TRUE(parts.has_value())
      << file << ": " << (parts ? "" : parts.error().message());
  if (!parts.has_value() || parts->empty()) {
    return {};
  }
  const base::bridge::oiio::ExrReadPart& part = parts->front();
  std::vector<std::size_t> columns;
  for (std::size_t index = 0; index < part.channels.size(); ++index) {
    if (part.channels.at(index).starts_with(std::string(var) + ".")) {
      columns.push_back(index);
    }
  }
  const std::size_t width = part.channels.size();
  std::vector<float> values;
  for (std::size_t pixel = 0; pixel < part.pixels.size() / width; ++pixel) {
    for (const std::size_t column : columns) {
      values.push_back(part.pixels.at((pixel * width) + column));
    }
  }
  return values;
}

// Expects the render var `var` to hold the same image in `rendered` and in
// `reference`, up to the rounding of the films' merges. Also expects a real
// image, not one value everywhere, which any render would match.
void ExpectSameImage(const std::filesystem::path& rendered,
                     const std::filesystem::path& reference,
                     std::string_view var) {
  const std::vector<float> written = VarOf(rendered, var);
  const std::vector<float> expected = VarOf(reference, var);
  ASSERT_EQ(written.size(), expected.size()) << rendered;
  ASSERT_FALSE(expected.empty()) << reference;
  const auto [least, most] = std::ranges::minmax(expected);
  EXPECT_GT(most - least, 0.1F) << reference << " " << var << " is flat";
  for (std::size_t index = 0; index < expected.size(); ++index) {
    const float tolerance = 1e-4F * std::max(1.0F, std::abs(expected[index]));
    ASSERT_NEAR(written[index], expected[index], tolerance)
        << rendered << " " << var << " at " << index;
  }
}

// A stand-in for tev. It is a TCP socket that listens on the IPv4 or IPv6
// loopback. It tells whether a display connected and began an image. The
// kernel accepts a connection into the socket's backlog. The kernel keeps
// what the display sent, even after the display closes the connection. So
// the test reads it once the render has ended.
class FakeTev {
 public:
  // Listens on the loopback of `family`, AF_INET or AF_INET6, at `port`.
  // A `port` of 0 lets the system choose one. Listening tells whether it
  // could.
  FakeTev(int family, std::uint16_t port) {
    // Close-on-exec, so the umbra processes that the test spawns do not
    // inherit the socket.
    socket_ = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (socket_ < 0) {
      return;
    }
    const int yes = 1;
    setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_storage address{};
    socklen_t size = 0;
    if (family == AF_INET6) {
      auto& ipv6 = reinterpret_cast<sockaddr_in6&>(address);
      ipv6.sin6_family = AF_INET6;
      ipv6.sin6_port = htons(port);
      ipv6.sin6_addr = in6addr_loopback;
      size = sizeof(ipv6);
    } else {
      auto& ipv4 = reinterpret_cast<sockaddr_in&>(address);
      ipv4.sin_family = AF_INET;
      ipv4.sin_port = htons(port);
      ipv4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      size = sizeof(ipv4);
    }
    if (bind(socket_, reinterpret_cast<sockaddr*>(&address), size) != 0 ||
        listen(socket_, 4) != 0 ||
        getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &size) !=
            0) {
      close(socket_);
      socket_ = -1;
      return;
    }
    port_ = ntohs(family == AF_INET6
                      ? reinterpret_cast<sockaddr_in6&>(address).sin6_port
                      : reinterpret_cast<sockaddr_in&>(address).sin_port);
  }
  FakeTev(const FakeTev&) = delete;
  FakeTev& operator=(const FakeTev&) = delete;
  FakeTev(FakeTev&&) = delete;
  FakeTev& operator=(FakeTev&&) = delete;
  // Stops listening.
  ~FakeTev() {
    if (socket_ >= 0) {
      close(socket_);
    }
  }

  // Whether it listens. It does when the loopback of its family exists and
  // its port was free.
  [[nodiscard]] bool Listening() const { return socket_ >= 0; }
  // The port it listens at.
  [[nodiscard]] std::uint16_t Port() const { return port_; }

  // Whether a display connected since the last call, with a first packet
  // that creates an image. The packet's 4-byte size comes first, then its
  // type. Type 4 is tev's create-image packet.
  bool ReceivedAnImage() {
    pollfd pending{.fd = socket_, .events = POLLIN, .revents = 0};
    if (poll(&pending, 1, 0) != 1) {
      return false;
    }
    const int connection = accept(socket_, nullptr, nullptr);
    if (connection < 0) {
      return false;
    }
    std::array<std::uint8_t, 5> head{};
    const auto received =
        recv(connection, head.data(), head.size(), MSG_WAITALL);
    close(connection);
    return received == static_cast<ssize_t>(head.size()) && head.back() == 4;
  }

 private:
  // The listening socket. -1 when it could not listen.
  int socket_ = -1;
  // The port it listens at, in host order.
  std::uint16_t port_ = 0;
};

// The fixture of every test: a fresh directory, and helpers that run umbra
// in it.
class EndToEndTest : public testing::Test {
 protected:
  // Creates the test's directory, empty.
  void SetUp() override {
#ifdef UMBRA_END_TO_END_TEST_UNDER_TSAN
    // OpenUSD reads this variable as its libraries load, before it loads its
    // plugins. Every umbra that the test spawns inherits it.
    // NOLINTNEXTLINE(concurrency-mt-unsafe): no thread of the test runs yet.
    ASSERT_EQ(setenv("PXR_WORK_THREAD_LIMIT", "1", 1), 0);
#endif
    const auto* info = testing::UnitTest::GetInstance()->current_test_info();
    directory_ = std::filesystem::temp_directory_path() /
                 std::format("umbra-end-to-end-{}-{}", getpid(), info->name());
    std::filesystem::remove_all(directory_);
    std::filesystem::create_directories(directory_);
  }

  // Removes the test's directory, unless the test failed.
  void TearDown() override {
    if (!HasFailure()) {
      std::filesystem::remove_all(directory_);
    }
  }

  // Writes `stage` as the scene, and returns the scene's path.
  std::filesystem::path WriteScene(const std::string& stage) {
    const std::filesystem::path scene = directory_ / "scene.usda";
    std::ofstream(scene) << stage;
    return scene;
  }

  // The directory of the scene's render settings under `root`. It holds
  // their run directories and their movies.
  [[nodiscard]] std::filesystem::path SettingsOf(std::string_view root) const {
    return directory_ / root / "scene" / "final";
  }

  // The run directory of the scene's frames `frames` under `root`, such as
  // "1-12" or "1-3x2".
  [[nodiscard]] std::filesystem::path RunOf(std::string_view root,
                                            std::string_view frames) const {
    return SettingsOf(root) / frames;
  }

  // The file of frame `frame` of the run of `frames` under `root`.
  [[nodiscard]] std::filesystem::path FrameOf(std::string_view root,
                                              std::string_view frames,
                                              int frame) const {
    return RunOf(root, frames) / std::format("beauty.{:04}.exr", frame);
  }

  // Starts `umbra encode <options> <scene>` on the runs under `root`. Its
  // stderr goes to a file named after `root`.
  std::unique_ptr<Umbra> Encode(std::string_view root,
                                const std::filesystem::path& scene,
                                std::vector<std::string> options = {}) {
    std::vector<std::string> arguments{
        "encode",
        std::format("--root={}", (directory_ / root).string()),
    };
    std::ranges::move(options, std::back_inserter(arguments));
    arguments.push_back(scene.string());
    return std::make_unique<Umbra>(
        std::move(arguments),
        directory_ / std::format("{}-encode-{}.log", root, renders_++));
  }

  // Starts `umbra render <options> <scene>`, writing under `root`. Its
  // stderr goes to a file named after `root`.
  std::unique_ptr<Umbra> Render(std::string_view root,
                                const std::filesystem::path& scene,
                                std::vector<std::string> options) {
    std::vector<std::string> arguments{
        "render",
        std::format("--root={}", (directory_ / root).string()),
    };
    std::ranges::move(options, std::back_inserter(arguments));
    arguments.push_back(scene.string());
    return std::make_unique<Umbra>(
        std::move(arguments),
        directory_ / std::format("{}-{}.log", root, renders_++));
  }

  // Runs `umbra render --dry-run <options> <scene>` under the root "run".
  // Returns how it ended, and its stdout.
  std::pair<Ended, std::string> DryRun(const std::filesystem::path& scene,
                                       std::vector<std::string> options = {}) {
    std::vector<std::string> arguments{
        "render",
        "--dry-run",
        std::format("--root={}", (directory_ / "run").string()),
    };
    std::ranges::move(options, std::back_inserter(arguments));
    arguments.push_back(scene.string());
    const std::filesystem::path output =
        directory_ / std::format("dry-run-{}.json", renders_);
    Umbra umbra(std::move(arguments),
                directory_ / std::format("dry-run-{}.log", renders_++), output);
    Ended ended = umbra.Wait();
    return {std::move(ended), Contents(output)};
  }

  // Runs `umbra stats <arguments>`. Returns how it ended, and its stdout.
  std::pair<Ended, std::string> Stats(std::vector<std::string> arguments) {
    arguments.insert(arguments.begin(), "stats");
    const std::filesystem::path output =
        directory_ / std::format("stats-{}.txt", renders_);
    Umbra umbra(std::move(arguments),
                directory_ / std::format("stats-{}.log", renders_++), output);
    Ended ended = umbra.Wait();
    return {std::move(ended), Contents(output)};
  }

  // Runs `umbra stats --root=<root> <options> <scene>`. Returns how it
  // ended, and its stdout.
  std::pair<Ended, std::string> StatsOf(std::string_view root,
                                        const std::filesystem::path& scene,
                                        std::vector<std::string> options = {}) {
    options.insert(options.begin(),
                   std::format("--root={}", (directory_ / root).string()));
    options.push_back(scene.string());
    return Stats(std::move(options));
  }

  // Starts `umbra join <options>`. Its stderr goes to a file named after
  // `name`.
  std::unique_ptr<Umbra> Join(std::string_view name,
                              std::vector<std::string> options) {
    std::vector<std::string> arguments{"join"};
    std::ranges::move(options, std::back_inserter(arguments));
    return std::make_unique<Umbra>(std::move(arguments),
                                   directory_ / std::format("{}.log", name));
  }

  // Renders `scene` under `root` with `options`, on a cluster. The
  // coordinator node has no render node of its own. Two render nodes join its
  // cluster on `interface`, each on cpu0. The test stops them once the
  // coordinator node ends. Returns how the coordinator node ended.
  Ended RenderOnACluster(std::string_view root,
                         const std::filesystem::path& scene,
                         const std::string& interface,
                         std::vector<std::string> options = {}) {
    const std::string cluster = std::format("e2e-{}", getpid());
    std::vector<std::string> coordinator_node{
        "--devices=none",
        std::format("--cluster={}", cluster),
        std::format("--interface={}", interface),
    };
    std::ranges::move(options, std::back_inserter(coordinator_node));
    auto run = Render(root, scene, coordinator_node);
    const std::vector<std::string> node{
        std::format("--cluster={}", cluster),
        std::format("--interface={}", interface),
        "--devices=cpu0",
    };
    auto first = Join("first", node);
    auto second = Join("second", node);
    const Ended ended = run->Wait();
    for (Umbra* const one : {first.get(), second.get()}) {
      one->Signal(SIGTERM);
      const Ended stopped = one->Wait();
      EXPECT_EQ(stopped.status, 0) << stopped.errors;
    }
    return ended;
  }

  // The test's own directory, under the system's temporary directory.
  std::filesystem::path directory_;
  // How many renders, encodes and dry runs the test started. The count
  // gives each one's log a name of its own.
  int renders_ = 0;
};

// `umbra render` on one machine renders every frame with the render node it
// forks. That render node joins its coordinator node over the loopback. Two
// such renders give the same images. The test needs no multicast, so it runs on
// any machine. It is the one-machine half of
// OneMachineAndAClusterRenderTheSameImages, which needs a cluster.
TEST_F(EndToEndTest, OneMachineRendersWithTheRenderNodeOfItsFork) {
  const auto scene = WriteScene(StageOf(2, 24, 16, 8));

  const Ended first = Render("first", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(first.status, 0) << first.errors;
  EXPECT_TRUE(first.errors.contains("joined")) << first.errors;
  const Ended again = Render("again", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(again.status, 0) << again.errors;

  for (const int frame : {1, 2}) {
    ASSERT_TRUE(std::filesystem::exists(FrameOf("first", "1-2", frame)));
    ExpectSameImage(FrameOf("again", "1-2", frame),
                    FrameOf("first", "1-2", frame), "color");
  }
}

// A .usda that references an Alembic file renders the archive's geometry
// as it moves. OpenUSD's usdAbc plugin reads the file as a layer. The quad
// of tests/base/bridge/usd/data/animated.abc slides and stretches over its
// three time codes. So the first and last frames differ.
TEST_F(EndToEndTest, RendersAnAlembicFileAUsdaReferences) {
  const auto scene = WriteScene(std::format(R"(#usda 1.0
(
    startTimeCode = 1
    endTimeCode = 3
    renderSettingsPrimPath = "/Render/final"
)

def Xform "World"
{{
    def Camera "camera"
    {{
        float focalLength = 35
        float horizontalAperture = 36
        float verticalAperture = 24
        double3 xformOp:translate = (0, 0, 6)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }}

    def "geometry" (references = @{}@) {{}}

    def SphereLight "lamp"
    {{
        float inputs:radius = 0.5
        float inputs:intensity = 300
        double3 xformOp:translate = (0, 0, 6)
        uniform token[] xformOpOrder = ["xformOp:translate"]
    }}
}}

def Scope "Render"
{{
    def RenderSettings "final"
    {{
        rel camera = </World/camera>
        int2 resolution = (24, 16)
        int umbra:samplesPerPixel = 8
        rel products = </Render/beauty>
    }}

    def RenderProduct "beauty"
    {{
        token productName = "beauty.$F4.exr"
        rel orderedVars = </Render/color>
    }}

    def RenderVar "color"
    {{
        uniform string sourceName = "color"
        uniform token dataType = "color4f"
    }}
}}
)",
                                            UMBRA_TEST_ALEMBIC));

  const Ended ended = Render("abc", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(ended.status, 0) << ended.errors;

  const std::vector<float> first = VarOf(FrameOf("abc", "1-3", 1), "color");
  const std::vector<float> last = VarOf(FrameOf("abc", "1-3", 3), "color");
  ASSERT_EQ(first.size(), last.size());
  ASSERT_FALSE(first.empty());
  float largest_difference = 0.0F;
  for (std::size_t index = 0; index < first.size(); ++index) {
    largest_difference =
        std::max(largest_difference, std::abs(first[index] - last[index]));
  }
  EXPECT_GT(largest_difference, 0.1F) << "the archive's quad did not move";
}

// A cluster renders the same images as one machine. The test renders the
// stage once with `umbra render` alone. It renders it again on a coordinator
// node with two render nodes that join by mDNS. Both color and depth match,
// frame by frame. The test skips on a machine with no multicast interface.
TEST_F(EndToEndTest, OneMachineAndAClusterRenderTheSameImages) {
  const auto interface = MulticastInterface();
  if (!interface.has_value()) {
    GTEST_SKIP() << "no interface with multicast for mDNS";
  }
  const auto scene = WriteScene(StageOf(2, 24, 16, 8));

  const Ended local = Render("local", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(local.status, 0) << local.errors;
  const Ended cluster = RenderOnACluster("cluster", scene, *interface);
  ASSERT_EQ(cluster.status, 0) << cluster.errors;
  EXPECT_TRUE(cluster.errors.contains("joined")) << cluster.errors;

  for (const int frame : {1, 2}) {
    ExpectSameImage(FrameOf("cluster", "1-2", frame),
                    FrameOf("local", "1-2", frame), "color");
    ExpectSameImage(FrameOf("cluster", "1-2", frame),
                    FrameOf("local", "1-2", frame), "depth");
  }
}

// The too-few-passes hint fires when a frame has fewer passes than devices
// that fit it. Here P = 1 pass meets D = 2 devices that fit the frame, so one
// device sits idle. The hint fires only when the frame took at least 1 s. The
// test skips when the frame was faster, or when a render node joined too late.
TEST_F(EndToEndTest, TooFewPassesFiresOnOneSamplePerPixelOnTwoDevices) {
  const auto interface = MulticastInterface();
  if (!interface.has_value()) {
    GTEST_SKIP() << "no interface with multicast for mDNS";
  }
  const auto scene = WriteScene(StageOf(1, 640, 480, 1));

  const Ended ended = RenderOnACluster("cluster", scene, *interface);
  ASSERT_EQ(ended.status, 0) << ended.errors;

  const std::string stats =
      Contents(RunOf("cluster", "1-1") / "stats.0001.json");
  ASSERT_FALSE(stats.empty());
  constexpr std::string_view kRender = "\"render_seconds\":";
  const std::size_t at = stats.find(kRender);
  ASSERT_NE(at, std::string::npos) << stats;
  const std::string_view seconds =
      std::string_view(stats).substr(at + kRender.size());
  double render = 0.0;
  std::from_chars(std::to_address(seconds.begin()),
                  std::to_address(seconds.end()), render);
  const bool fired = stats.contains("\"too-few-passes\"");
  // A render node that joined after the one pass rendered took no part in
  // the frame. On a loaded machine, a render node can join that late.
  std::size_t fit = 0;
  for (std::size_t from = stats.find("\"fit\":\"fits\"");
       from != std::string::npos;
       from = stats.find("\"fit\":\"fits\"", from + 1)) {
    ++fit;
  }
  if (fit < 2) {
    GTEST_SKIP() << "the frame had " << fit
                 << " device that fit it: a render node joined too late";
  }
  if (render < 1.0) {
    EXPECT_FALSE(fired) << stats;
    GTEST_SKIP() << "the frame rendered in " << render
                 << " s: under the 1 s the hint waits for";
  }
  EXPECT_TRUE(fired) << stats;
  EXPECT_TRUE(ended.errors.contains("the frame has 1 pass for 2 devices"))
      << ended.errors;
}

// A suspended render resumes to the same images as a render never
// suspended. SIGTERM suspends the render. It exits with 75 and keeps its
// frame in progress in its checkpoint. The render node of the fork ignores
// the signal. The same command again resumes the run and says so.
TEST_F(EndToEndTest, ASuspendedRenderResumesToTheSameImages) {
  constexpr int kFrames = 12;
  const auto scene = WriteScene(StageOf(kFrames, 24, 16, 64));
  const Ended reference =
      Render("reference", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(reference.status, 0) << reference.errors;

  auto run = Render("run", scene, {"--devices=cpu0"});
  ASSERT_TRUE(AwaitFile(FrameOf("run", "1-12", 1)));
  run->Signal(SIGTERM);
  const Ended suspended = run->Wait();
  ASSERT_EQ(suspended.status, 75) << suspended.errors;
  EXPECT_TRUE(std::filesystem::exists(RunOf("run", "1-12") / "checkpoint"));
  EXPECT_TRUE(suspended.errors.contains(
      "; running the same command again resumes the run"))
      << suspended.errors;
  EXPECT_FALSE(suspended.errors.contains("Lost render node"))
      << suspended.errors;
  EXPECT_FALSE(std::filesystem::exists(FrameOf("run", "1-12", kFrames)));

  const Ended resumed = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(resumed.status, 0) << resumed.errors;
  const std::size_t line = resumed.errors.find(
      std::format("Resuming the run in '{}' from its checkpoint, at frame ",
                  RunOf("run", "1-12").string()));
  ASSERT_NE(line, std::string::npos) << resumed.errors;
  EXPECT_NE(resumed.errors.find(
                std::format(" of the 64 passes of {}",
                            (RunOf("run", "1-12") / "beauty.").string()),
                line),
            std::string::npos)
      << resumed.errors;
  EXPECT_FALSE(std::filesystem::exists(RunOf("run", "1-12") / "checkpoint"));
  for (int frame = 1; frame <= kFrames; ++frame) {
    ExpectSameImage(FrameOf("run", "1-12", frame),
                    FrameOf("reference", "1-12", frame), "color");
    EXPECT_TRUE(std::filesystem::exists(RunOf("run", "1-12") /
                                        std::format("stats.{:04}.json", frame)))
        << frame;
  }
}

// umbra refuses the checkpoint of a run that has changed since, and keeps
// it. Here the scene changes. The error names what changed and says to
// remove the run directory.
TEST_F(EndToEndTest, ACheckpointOfARunThatChangedIsRefusedAndKept) {
  const auto scene = WriteScene(StageOf(12, 24, 16, 64));
  auto run = Render("run", scene, {"--devices=cpu0"});
  ASSERT_TRUE(AwaitFile(FrameOf("run", "1-12", 1)));
  run->Signal(SIGTERM);
  const Ended suspended = run->Wait();
  ASSERT_EQ(suspended.status, 75) << suspended.errors;
  WriteScene(StageOf(12, 24, 16, 32));

  const Ended refused = Render("run", scene, {"--devices=cpu0"})->Wait();
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains("changed")) << refused.errors;
  EXPECT_TRUE(refused.errors.contains(std::format(
      "remove '{}' to render again", RunOf("run", "1-12").string())))
      << refused.errors;
  EXPECT_TRUE(std::filesystem::exists(RunOf("run", "1-12") / "checkpoint"));
}

// umbra refuses a checkpoint that it cannot read, and keeps it. The usage
// error says to remove the run directory.
TEST_F(EndToEndTest, ACorruptCheckpointIsRefusedAndKept) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const std::filesystem::path directory = RunOf("run", "1-1");
  std::filesystem::create_directories(directory);
  std::ofstream(directory / "checkpoint") << "not an OpenEXR file";

  const Ended refused = Render("run", scene, {"--devices=cpu0"})->Wait();
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains("the checkpoint cannot be resumed"))
      << refused.errors;
  EXPECT_TRUE(refused.errors.contains(
      std::format("remove '{}' to render again", directory.string())))
      << refused.errors;
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint"));
}

// The number after `key` in `text`, from `from` on, or none.
std::optional<std::uint64_t> NumberAfter(std::string_view text,
                                         std::string_view key,
                                         std::size_t from) {
  const std::size_t at = text.find(key, from);
  if (at == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view digits = text.substr(at + key.size());
  std::uint64_t number = 0;
  const auto [end, error] = std::from_chars(
      std::to_address(digits.begin()), std::to_address(digits.end()), number);
  return error == std::errc() && end != std::to_address(digits.begin())
             ? std::optional(number)
             : std::nullopt;
}

// A device's stats hold the rays it traced, by kind. A ball lit by a lamp
// traces rays of every kind: from the camera, bouncing off the ball, and
// toward the lamp.
TEST_F(EndToEndTest, TheStatsHoldTheRaysEachDeviceTraced) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended render = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(render.status, 0) << render.errors;
  const std::string stats = Contents(RunOf("run", "1-1") / "stats.0001.json");
  const std::size_t device = stats.find(R"("name":"cpu0")");
  ASSERT_NE(device, std::string::npos) << stats;
  const std::size_t rays = stats.find(R"("rays":{)", device);
  ASSERT_NE(rays, std::string::npos) << stats;
  for (const std::string_view kind :
       {R"("camera":)", R"("bounce":)", R"("shadow":)"}) {
    EXPECT_GT(NumberAfter(stats, kind, rays).value_or(0), 0U)
        << kind << " in " << stats;
  }
  // One camera ray per sample: 24 × 16 pixels at 8 passes.
  EXPECT_EQ(NumberAfter(stats, R"("camera":)", rays), 24U * 16U * 8U) << stats;
}

// umbra refuses a run directory that holds files and no checkpoint, before
// anything renders. Here the files are a completed run's and a user's. The
// error names the run directory and says to remove it. Every file in it
// stays. Once the user removes it, the same command renders again.
TEST_F(EndToEndTest, ARunDirectoryWithFilesAndNoCheckpointIsRefused) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended first = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(first.status, 0) << first.errors;
  const std::filesystem::path directory = RunOf("run", "1-1");
  ASSERT_TRUE(std::filesystem::exists(directory / "stats.0001.json"));
  std::ofstream(directory / "notes.txt") << "a user's";
  const auto written =
      std::filesystem::last_write_time(FrameOf("run", "1-1", 1));

  const Ended again = Render("run", scene, {"--devices=cpu0"})->Wait();
  EXPECT_EQ(again.status, 2) << again.errors;
  EXPECT_TRUE(again.errors.contains(
      std::format("the run directory '{}'", directory.string())))
      << again.errors;
  EXPECT_TRUE(again.errors.contains(
      std::format("remove '{}' to render again", directory.string())))
      << again.errors;
  EXPECT_EQ(std::filesystem::last_write_time(FrameOf("run", "1-1", 1)),
            written);
  EXPECT_TRUE(std::filesystem::exists(directory / "notes.txt"));

  std::filesystem::remove_all(directory);
  const Ended anew = Render("run", scene, {"--devices=cpu0"})->Wait();
  EXPECT_EQ(anew.status, 0) << anew.errors;
  EXPECT_TRUE(std::filesystem::exists(FrameOf("run", "1-1", 1)));
}

// What the run directory holds decides what a run does, so no option says
// it. Each old option of that kind is an unknown option, and nothing is
// written.
TEST_F(EndToEndTest, TheRunDirectoryOptionsAreUnknown) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  for (const std::string_view option : {
           "--overwrite",
           "--resume",
           "--stats",
           "--no-checkpoint",
           "--checkpoint-interval=10m",
       }) {
    const Ended ended = Render("run", scene, {std::string(option)})->Wait();
    EXPECT_EQ(ended.status, 2) << option << ": " << ended.errors;
    EXPECT_TRUE(ended.errors.contains("unknown option"))
        << option << ": " << ended.errors;
  }
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// A cancelled render exits with 130 and leaves no checkpoint. A first
// Ctrl-C only asks for confirmation, which off a terminal is a log line. A
// second Ctrl-C within 5 s cancels. The render node of the fork ignores the
// signal.
TEST_F(EndToEndTest, ACancelledRenderLeavesNoCheckpoint) {
  const auto scene = WriteScene(StageOf(12, 24, 16, 512));
  auto run = Render("run", scene, {"--devices=cpu0"});
  ASSERT_TRUE(AwaitFile(FrameOf("run", "1-12", 1)));
  run->Signal(SIGINT);
  ASSERT_TRUE(run->HasWritten("Ctrl-C again within 5 s to cancel"));
  run->Signal(SIGINT);
  const Ended cancelled = run->Wait();
  ASSERT_EQ(cancelled.status, 130) << cancelled.errors;
  EXPECT_TRUE(cancelled.errors.contains("Ctrl-C again within 5 s to cancel"))
      << cancelled.errors;
  EXPECT_FALSE(std::filesystem::exists(RunOf("run", "1-12") / "checkpoint"));
  EXPECT_FALSE(cancelled.errors.contains("Lost render node"))
      << cancelled.errors;
}

// One Ctrl-C cancels nothing, and a suspend ignores later signals. A
// SIGTERM after one Ctrl-C still suspends, and says how to resume. Once the
// run suspends, a Ctrl-C or another SIGTERM changes nothing. umbra then
// says that only Ctrl-\ ends it at once.
//
// Each signal waits for the line that shows the one before was taken. The
// kernel delivers signals pending together lowest number first, SIGINT
// before SIGTERM. Two pending signals of one kind count as one.
TEST_F(EndToEndTest, OneCtrlCCancelsNothingAndASuspendIgnoresLaterSignals) {
  const auto scene = WriteScene(StageOf(24, 24, 16, 512));
  auto run = Render("run", scene, {"--devices=cpu0"});
  ASSERT_TRUE(AwaitFile(FrameOf("run", "1-24", 1)));
  run->Signal(SIGINT);
  ASSERT_TRUE(run->HasWritten("Ctrl-C again within 5 s to cancel"));
  run->Signal(SIGTERM);
  ASSERT_TRUE(run->HasWritten("Suspending:"));
  run->Signal(SIGINT);
  run->Signal(SIGTERM);
  const Ended suspended = run->Wait();
  ASSERT_EQ(suspended.status, 75) << suspended.errors;
  EXPECT_TRUE(suspended.errors.contains("Ctrl-C again within 5 s to cancel"))
      << suspended.errors;
  EXPECT_TRUE(
      suspended.errors.contains("already suspending; Ctrl-\\ ends at once\n"))
      << suspended.errors;
  EXPECT_TRUE(suspended.errors.contains(
      "; running the same command again resumes the run"))
      << suspended.errors;
  EXPECT_TRUE(std::filesystem::exists(RunOf("run", "1-24") / "checkpoint"));
}

// Two tasks of a render farm that share a root render and encode as one.
// The tasks run at once, each on frames of its own of one scene and
// settings. They share the root, as on a shared disk. Each task writes into
// a run directory named after its frames. Its report holds one file per
// frame. Then `umbra encode`, given the settings by name, joins their frames
// into one movie beside them.
TEST_F(EndToEndTest, FarmTasksSharingARootRenderAndEncodeAsOne) {
  const auto scene = WriteScene(StageOf(4, 24, 16, 8));

  auto first = Render("farm", scene, {"--devices=cpu0", "--frames=1..2"});
  auto second = Render("farm", scene, {"--devices=cpu0", "--frames=3..4"});
  const Ended first_ended = first->Wait();
  const Ended second_ended = second->Wait();
  ASSERT_EQ(first_ended.status, 0) << first_ended.errors;
  ASSERT_EQ(second_ended.status, 0) << second_ended.errors;

  for (const auto& [frames, frame] :
       {std::pair{"1-2", 1}, {"1-2", 2}, {"3-4", 3}, {"3-4", 4}}) {
    EXPECT_TRUE(std::filesystem::exists(FrameOf("farm", frames, frame)))
        << frames << " " << frame;
    const std::string stats = Contents(RunOf("farm", frames) /
                                       std::format("stats.{:04}.json", frame));
    EXPECT_TRUE(stats.starts_with("{\"schema\":1,")) << stats;
    EXPECT_TRUE(stats.contains(std::format("\"frame\":{},", frame))) << stats;
    EXPECT_TRUE(stats.ends_with("}\n")) << stats;
  }
  for (const std::string_view frames : {"1-2", "3-4"}) {
    EXPECT_FALSE(std::filesystem::exists(RunOf("farm", frames) / "checkpoint"));
    EXPECT_FALSE(
        std::filesystem::exists(RunOf("farm", frames) / "stats.jsonl"));
  }

  const Ended encoded =
      Encode("farm", scene, {"--render-settings=final"})->Wait();
  ASSERT_EQ(encoded.status, 0) << encoded.errors;
  EXPECT_TRUE(encoded.errors.contains("4 frames")) << encoded.errors;
  EXPECT_TRUE(std::filesystem::exists(SettingsOf("farm") / "beauty.mp4"));
}

// The run directory is named after the frames and the step. A run without
// --frames renders the stage's time codes into "1-3". A run with --step=2
// renders frames 1 and 3 into "1-3x2".
TEST_F(EndToEndTest, TheRunDirectoryIsNamedAfterTheFramesAndTheStep) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));

  const Ended stage = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(stage.status, 0) << stage.errors;
  const Ended stepped =
      Render("run", scene, {"--devices=cpu0", "--step=2"})->Wait();
  ASSERT_EQ(stepped.status, 0) << stepped.errors;

  EXPECT_TRUE(std::filesystem::exists(FrameOf("run", "1-3", 2)));
  EXPECT_TRUE(std::filesystem::exists(FrameOf("run", "1-3x2", 3)));
  EXPECT_FALSE(std::filesystem::exists(FrameOf("run", "1-3x2", 2)));
}

// A render ends with the command that shows its stats report: `umbra
// stats` on its scene, with its root. `umbra stats` shows the runs' totals
// with the spread of their frames' times, and one frame's render node in
// detail.
TEST_F(EndToEndTest, StatsShowsTheReportOfTheRunARenderNames) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  const Ended render = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(render.status, 0) << render.errors;
  EXPECT_TRUE(render.errors.contains(
      std::format("Stats: umbra stats {} --root={}\n", scene.string(),
                  (directory_ / "run").string())))
      << render.errors;

  const auto [ended, totals] = StatsOf("run", scene);
  ASSERT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(totals.contains("Frames 1 to 3: 3 frames in ")) << totals;
  EXPECT_TRUE(totals.contains("\n  frame time: median ")) << totals;
  EXPECT_FALSE(totals.contains("\nFrame 2: ")) << totals;
  EXPECT_FALSE(totals.contains("runs not completed")) << totals;

  const auto [shown, frame] = StatsOf("run", scene, {"--frame=2", "--node=1"});
  ASSERT_EQ(shown.status, 0) << shown.errors;
  EXPECT_TRUE(frame.contains("\nFrame 2: ")) << frame;
  EXPECT_TRUE(frame.contains("\n  Device cpu0 (cpu): fits\n")) << frame;

  const auto [refused, nothing] = StatsOf("run", scene, {"--node=1"});
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(nothing.empty()) << nothing;
}

// A render of one frame names its scene too, with the --render-settings it
// was given. `umbra stats` shows the one frame in detail.
TEST_F(EndToEndTest, StatsShowsTheOneFrameOfARun) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended render =
      Render("run", scene, {"--devices=cpu0", "--render-settings=final"})
          ->Wait();
  ASSERT_EQ(render.status, 0) << render.errors;
  EXPECT_TRUE(render.errors.contains(
      std::format("Stats: umbra stats {} --render-settings=final --root={}\n",
                  scene.string(), (directory_ / "run").string())))
      << render.errors;

  const auto [ended, frame] =
      StatsOf("run", scene, {"--render-settings=final"});
  ASSERT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(frame.contains("\nFrame 1: ")) << frame;
}

// `umbra stats` joins every run of the scene's settings, as `umbra encode`
// does: two tasks of a render farm show as one run.
TEST_F(EndToEndTest, StatsJoinsTheRunsOfTheSettings) {
  const auto scene = WriteScene(StageOf(4, 24, 16, 8));
  for (const std::string_view frames : {"--frames=1..2", "--frames=3..4"}) {
    const Ended render =
        Render("run", scene, {"--devices=cpu0", std::string(frames)})->Wait();
    ASSERT_EQ(render.status, 0) << render.errors;
  }

  const auto [ended, totals] = StatsOf("run", scene);
  ASSERT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(totals.contains("Frames 1 to 4: 4 frames in ")) << totals;
}

// The run of the default time shows its frame, `default`. It joins as one
// more frame beside the runs of frames.
TEST_F(EndToEndTest, StatsJoinsTheDefaultTimeAsAFrame) {
  std::string still = StageOf(2, 24, 16, 8);
  for (const std::string_view line :
       {"    startTimeCode = 1\n", "    endTimeCode = 2\n"}) {
    still.erase(still.find(line), line.size());
  }
  const auto scene = WriteScene(still);
  const Ended rendered = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(rendered.status, 0) << rendered.errors;
  const auto [one, frame] = StatsOf("run", scene);
  ASSERT_EQ(one.status, 0) << one.errors;
  EXPECT_TRUE(frame.contains("\nFrame default: ")) << frame;

  WriteScene(StageOf(2, 24, 16, 8));
  const Ended frames = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(frames.status, 0) << frames.errors;
  const auto [both, totals] = StatsOf("run", scene);
  ASSERT_EQ(both.status, 0) << both.errors;
  EXPECT_TRUE(totals.contains("Frames default to 2: 3 frames in ")) << totals;
}

// `umbra stats` refuses a frame that two runs both hold, as `umbra encode`
// does. The error names the frame and both run directories.
TEST_F(EndToEndTest, StatsRefusesAFrameThatTwoRunsHold) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  for (const std::string_view frames : {"--frames=1..2", "--frames=2..3"}) {
    const Ended render =
        Render("run", scene, {"--devices=cpu0", std::string(frames)})->Wait();
    ASSERT_EQ(render.status, 0) << render.errors;
  }

  const auto [ended, nothing] = StatsOf("run", scene);
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains(
      std::format("'stats.0002.json' in '{}' and '{}'",
                  RunOf("run", "1-2").string(), RunOf("run", "2-3").string())))
      << ended.errors;
  EXPECT_TRUE(nothing.empty()) << nothing;
}

// A run that holds a checkpoint joins with the frames it has written. The
// totals name it, with how many of its frames have a stats file.
TEST_F(EndToEndTest, StatsCountsARunNotCompleted) {
  const auto scene = WriteScene(StageOf(4, 24, 16, 8));
  for (const std::string_view frames : {"--frames=1..2", "--frames=3..4"}) {
    const Ended render =
        Render("run", scene, {"--devices=cpu0", std::string(frames)})->Wait();
    ASSERT_EQ(render.status, 0) << render.errors;
  }
  // The run of 3 to 4 stands for one that was suspended after frame 3.
  std::ofstream(RunOf("run", "3-4") / "checkpoint") << "bytes";
  std::filesystem::remove(RunOf("run", "3-4") / "stats.0004.json");

  const auto [ended, totals] = StatsOf("run", scene);
  ASSERT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(totals.contains("Frames 1 to 3: 3 frames in ")) << totals;
  EXPECT_TRUE(totals.contains("\n  runs not completed: 3-4 (1 of 2 frames)\n"))
      << totals;
}

// A scene with no run is a usage error, which names the command that
// renders it. A run directory or a stats file is no scene: umbra fails to
// read it.
TEST_F(EndToEndTest, StatsRefusesAMissingRunAndAPathThatIsNoScene) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const auto [missing, none] = StatsOf("run", scene);
  EXPECT_EQ(missing.status, 2) << missing.errors;
  EXPECT_TRUE(missing.errors.contains(
      std::format("'umbra render {} --root={}'", scene.string(),
                  (directory_ / "run").string())))
      << missing.errors;

  const Ended render = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(render.status, 0) << render.errors;
  for (const std::filesystem::path& path :
       {RunOf("run", "1-1"), RunOf("run", "1-1") / "stats.0001.json"}) {
    const auto [ended, nothing] = Stats({path.string()});
    EXPECT_EQ(ended.status, 1) << path << ": " << ended.errors;
    EXPECT_TRUE(nothing.empty()) << nothing;
  }
}

// `umbra stats` compares the runs with a base, as text and as JSON. The
// base is the same scene and settings under another root, other settings
// of the same scene, or another scene. Each value the base leaves out is
// the runs' own. A base that is the runs themselves is refused, and so is
// --node, since a comparison shows one run's figures only.
TEST_F(EndToEndTest, StatsComparesTheRunsWithTheBaseEachOptionGives) {
  std::string stage = StageOf(3, 24, 16, 8);
  const std::string_view settings = "    def RenderSettings \"final\"\n";
  const std::size_t at = stage.find(settings);
  const std::size_t end = stage.find("    }\n", at) + 6;
  std::string preview = stage.substr(at, end - at);
  preview.replace(preview.find("final"), 5, "preview");
  stage.insert(end, "\n" + preview);
  const auto scene = WriteScene(stage);
  const std::filesystem::path other = directory_ / "other.usda";
  std::ofstream(other) << stage;
  for (const auto& [root, path, options] :
       std::vector<std::tuple<std::string_view, std::filesystem::path,
                              std::vector<std::string>>>{
           {"base", scene, {}},
           {"run", scene, {}},
           {"run", scene, {"--render-settings=preview"}},
           {"run", other, {}},
       }) {
    std::vector<std::string> rendered{"--devices=cpu0"};
    rendered.insert(rendered.end(), options.begin(), options.end());
    const Ended render = Render(root, path, rendered)->Wait();
    ASSERT_EQ(render.status, 0) << render.errors;
  }

  for (const std::string& base :
       {std::format("--compare-root={}", (directory_ / "base").string()),
        std::string("--compare-render-settings=preview"),
        std::format("--compare={}", other.string())}) {
    const auto [ended, text] = StatsOf("run", scene, {base});
    ASSERT_EQ(ended.status, 0) << base << ": " << ended.errors;
    EXPECT_TRUE(text.contains("\nFrames 1 to 3: 3 frames in both\n"))
        << base << ": " << text;
    EXPECT_TRUE(text.contains(" (was ")) << base << ": " << text;
  }

  const std::string against =
      std::format("--compare-root={}", (directory_ / "base").string());
  const auto [written, json] = StatsOf("run", scene, {"--json", against});
  ASSERT_EQ(written.status, 0) << written.errors;
  EXPECT_TRUE(json.contains(R"("only_in_base":[],"only_in_new":[]})")) << json;

  const auto [itself, none] =
      StatsOf("run", scene, {std::format("--compare={}", scene.string())});
  EXPECT_EQ(itself.status, 2) << itself.errors;
  EXPECT_TRUE(itself.errors.contains("themselves")) << itself.errors;
  EXPECT_TRUE(none.empty()) << none;

  const auto [refused, nothing] = StatsOf("run", scene, {"--node=1", against});
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(nothing.empty()) << nothing;
}

// `umbra encode` refuses a frame that two runs both hold, and frames with
// a hole. The error names the frames and the run directories, and no movie
// is written.
TEST_F(EndToEndTest, EncodeRefusesAFrameOfTwoRunsAndAFrameMissing) {
  const auto scene = WriteScene(StageOf(4, 24, 16, 8));
  for (const std::string_view frames : {"--frames=1..2", "--frames=2..3"}) {
    const Ended ended =
        Render("twice", scene, {"--devices=cpu0", std::string(frames)})->Wait();
    ASSERT_EQ(ended.status, 0) << ended.errors;
  }
  for (const std::string_view frames : {"--frames=1", "--frames=3..4"}) {
    const Ended ended =
        Render("hole", scene, {"--devices=cpu0", std::string(frames)})->Wait();
    ASSERT_EQ(ended.status, 0) << ended.errors;
  }

  const Ended twice = Encode("twice", scene)->Wait();
  EXPECT_EQ(twice.status, 2) << twice.errors;
  EXPECT_TRUE(twice.errors.contains(std::format(
      "'beauty.0002.exr' in '{}' and '{}'", RunOf("twice", "1-2").string(),
      RunOf("twice", "2-3").string())))
      << twice.errors;
  const Ended hole = Encode("hole", scene)->Wait();
  EXPECT_EQ(hole.status, 2) << hole.errors;
  EXPECT_TRUE(hole.errors.contains("lack frame: 2")) << hole.errors;
  EXPECT_TRUE(hole.errors.contains(RunOf("hole", "1-1").string()))
      << hole.errors;
  EXPECT_TRUE(hole.errors.contains(RunOf("hole", "3-4").string()))
      << hole.errors;
  EXPECT_FALSE(std::filesystem::exists(SettingsOf("twice") / "beauty.mp4"));
  EXPECT_FALSE(std::filesystem::exists(SettingsOf("hole") / "beauty.mp4"));
}

// `umbra encode` never replaces a movie. Here one product's movie is
// already beside the run directories. The error names that movie and says
// to remove it, and no product's movie is written. Once the user removes
// the movie, `umbra encode` writes them all.
TEST_F(EndToEndTest, EncodeRefusesAMovieThatExistsUntilItIsDeleted) {
  std::string stage = StageOf(2, 24, 16, 8);
  const auto replace = [&stage](std::string_view text, std::string_view with) {
    stage.replace(stage.find(text), text.size(), with);
  };
  replace("rel products = </Render/beauty>",
          "rel products = [</Render/beauty>, </Render/plate>]");
  replace(R"(    def RenderVar "color")", R"(    def RenderProduct "plate"
    {
        token productName = "plate.$F4.exr"
        rel orderedVars = </Render/color>
    }

    def RenderVar "color")");
  const auto scene = WriteScene(stage);
  const Ended rendered = Render("movie", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(rendered.status, 0) << rendered.errors;
  const std::filesystem::path beauty = SettingsOf("movie") / "beauty.mp4";
  const std::filesystem::path plate = SettingsOf("movie") / "plate.mp4";
  std::ofstream(beauty) << "an earlier movie\n";

  const Ended refused = Encode("movie", scene)->Wait();
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains(std::format(
      "umbra never replaces a movie; remove '{}' to encode it again",
      beauty.string())))
      << refused.errors;
  EXPECT_EQ(Contents(beauty), "an earlier movie\n");
  EXPECT_FALSE(std::filesystem::exists(plate));

  std::filesystem::remove(beauty);
  const Ended encoded = Encode("movie", scene)->Wait();
  ASSERT_EQ(encoded.status, 0) << encoded.errors;
  EXPECT_GT(std::filesystem::file_size(beauty), 0U);
  EXPECT_GT(std::filesystem::file_size(plate), 0U);
}

// `umbra encode` takes no --overwrite, since it never replaces a movie. The
// option is unknown, a usage error.
TEST_F(EndToEndTest, EncodeHasNoOverwriteOption) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Encode("run", scene, {"--overwrite"})->Wait();
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("unknown option '--overwrite'"))
      << ended.errors;
}

// --devices=none without --cluster is a usage error. A coordinator node without
// devices renders only with render nodes that join it, so it needs a
// cluster.
TEST_F(EndToEndTest, DevicesNoneWithoutAClusterIsAUsageError) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {"--devices=none"})->Wait();
  EXPECT_EQ(ended.status, 2);
  EXPECT_TRUE(ended.errors.contains(
      "--devices=none needs --cluster: without devices of its own, the "
      "coordinator node renders only with render nodes that join it"))
      << ended.errors;
}

// --dry-run checks a render without rendering it, and prints what it would
// render. The output holds umbra's build, which penumbra checks. It holds
// the scene, the settings, their directory and the frames.
// A dry run creates nothing, not even the root. Here --frames and --step
// pick the frames, and a device the machine lacks does not fail it.
TEST_F(EndToEndTest, ADryRunPrintsWhatItWouldRenderAndWritesNothing) {
  const auto scene = WriteScene(StageOf(6, 24, 16, 8));
  const auto [ended, output] =
      DryRun(scene, {"--frames=2..6", "--step=2", "--devices=cpu99"});
  EXPECT_EQ(ended.status, 0) << ended.errors;
  const base::core::Build build = base::core::ThisBuild();
  EXPECT_EQ(output, std::format("{{\"version\":\"{}\",\"commit\":\"{}\","
                                "\"scene\":\"scene\",\"settings\":\"final\","
                                "\"directory\":\"{}\",\"frames\":[2.0,4.0,"
                                "6.0]}}\n",
                                build.version, build.commit,
                                SettingsOf("run").string()));
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// Without --frames, a dry run prints every frame of the stage's range.
TEST_F(EndToEndTest, ADryRunWithoutFramesGivesTheStagesRange) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  const auto [ended, output] = DryRun(scene);
  EXPECT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(output.contains("\"frames\":[1.0,2.0,3.0]")) << output;
}

// A dry run refuses what a render refuses, with the same message and exit
// status 2. Here no RenderSettings prim has the name it gives. The message
// lists the names the stage's settings have. --settings is no option.
TEST_F(EndToEndTest, ADryRunRefusesSettingsThatAreNotThere) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  const auto [ended, output] = DryRun(scene, {"--render-settings=draft"});
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("'draft'")) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("named: final")) << ended.errors;
  EXPECT_TRUE(output.empty()) << output;
  const auto [old, old_output] = DryRun(scene, {"--settings=/Render/final"});
  EXPECT_EQ(old.status, 2) << old.errors;
  EXPECT_TRUE(old.errors.contains("unknown option '--settings'")) << old.errors;
  EXPECT_TRUE(old_output.empty()) << old_output;
}

// A render and an encode refuse a name that no RenderSettings prim has,
// as a dry run does. Both exit with the usage status, and name the name.
TEST_F(EndToEndTest, ARenderRefusesSettingsThatAreNotThere) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended render =
      Render("run", scene, {"--devices=cpu0", "--render-settings=draft"})
          ->Wait();
  EXPECT_EQ(render.status, 2) << render.errors;
  EXPECT_TRUE(render.errors.contains("'draft'")) << render.errors;
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
  const Ended encode =
      Encode("run", scene, {"--render-settings=draft"})->Wait();
  EXPECT_EQ(encode.status, 2) << encode.errors;
  EXPECT_TRUE(encode.errors.contains("'draft'")) << encode.errors;
}

// --render-settings names the settings by their prim's name, as the run
// directory does.
TEST_F(EndToEndTest, ADryRunFindsTheSettingsByName) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  const auto [ended, output] = DryRun(scene, {"--render-settings=final"});
  EXPECT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(output.contains("\"settings\":\"final\"")) << output;
}

// A name that two RenderSettings prims share names no settings. The message
// lists both prims' paths.
TEST_F(EndToEndTest, ADryRunRefusesANameThatTwoSettingsShare) {
  std::string stage = StageOf(3, 24, 16, 8);
  stage += "\ndef Scope \"Shot\"\n{\n    def RenderSettings \"final\" {}\n}\n";
  const auto scene = WriteScene(stage);
  const auto [ended, output] = DryRun(scene, {"--render-settings=final"});
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("/Render/final, /Shot/final"))
      << ended.errors;
  EXPECT_TRUE(output.empty()) << output;
}

// A dry run over several frames refuses a product whose name has no frame
// token, as a render does. Each frame would write over the last. The same
// product over one frame passes, and the dry run writes nothing.
TEST_F(EndToEndTest, ADryRunRefusesAProductWithoutAFrameTokenOverFrames) {
  std::string stage = StageOf(3, 24, 16, 8);
  const std::string_view named = "beauty.$F4.exr";
  stage.replace(stage.find(named), named.size(), "beauty.exr");
  const auto scene = WriteScene(stage);
  const auto [ended, output] = DryRun(scene);
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("beauty.exr")) << ended.errors;
  EXPECT_TRUE(output.empty()) << output;
  const auto [one, line] = DryRun(scene, {"--frames=2"});
  EXPECT_EQ(one.status, 0) << one.errors;
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// A device that the machine lacks, such as cpu99, is a usage error. The
// render node of the fork would refuse it, and never join. The coordinator node
// would wait for it, so the coordinator node refuses the device first.
TEST_F(EndToEndTest, ADeviceThatIsNoneOfTheMachinesIsAUsageError) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {"--devices=cpu99"})->Wait();
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("cpu99")) << ended.errors;
}

// The film interval is no option, since the coordinator node chooses each
// render node's film interval. --film-interval is unknown, a usage error.
TEST_F(EndToEndTest, TheFilmIntervalIsNoOption) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {"--film-interval=1,30"})->Wait();
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("unknown option '--film-interval'"))
      << ended.errors;
}

// The render node of the fork holds its coordinator node's cluster token. Here
// the token comes from UMBRA_CLUSTER_TOKEN, which the render node inherits.
// It proves the token, and joins.
TEST_F(EndToEndTest, TheRenderNodeOfTheForkHoldsTheClusterToken) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  // NOLINTNEXTLINE(concurrency-mt-unsafe): no other thread runs here.
  ASSERT_EQ(
      setenv("UMBRA_CLUSTER_TOKEN", "3f6c1a9e0b7d4e2f8a5c6b1d9e0f7a3c", 1), 0);
  const Ended ended = Render("run", scene, {"--devices=cpu0"})->Wait();
  // NOLINTNEXTLINE(concurrency-mt-unsafe): as above.
  unsetenv("UMBRA_CLUSTER_TOKEN");
  ASSERT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("joined")) << ended.errors;
}

// A token file that others than its owner may read is a usage error. The
// error says how to fix it. A token too short to be one is a usage error
// too.
TEST_F(EndToEndTest, ATokenFileOthersCanReadIsAUsageError) {
  const std::filesystem::path file = directory_ / "token";
  std::ofstream(file) << "3f6c1a9e0b7d4e2f8a5c6b1d9e0f7a3c\n";
  std::filesystem::permissions(file, std::filesystem::perms::owner_read |
                                         std::filesystem::perms::owner_write |
                                         std::filesystem::perms::group_read);
  const std::vector<std::string> options{
      "--cluster=e2e-token",
      std::format("--cluster-token-file={}", file.string()),
  };
  const Ended readable = Join("readable", options)->Wait();
  EXPECT_EQ(readable.status, 2) << readable.errors;
  EXPECT_TRUE(readable.errors.contains("chmod 600")) << readable.errors;

  std::filesystem::permissions(file, std::filesystem::perms::owner_read |
                                         std::filesystem::perms::owner_write);
  std::ofstream(file, std::ios::trunc) << "short\n";
  const Ended short_token = Join("short", options)->Wait();
  EXPECT_EQ(short_token.status, 2) << short_token.errors;
  EXPECT_TRUE(short_token.errors.contains("at least 16")) << short_token.errors;
}

// The display streams to the tev that its URL names. --display takes a URL
// of the form tev://<host>:<port>, with an IPv6 host in brackets. umbra
// connects to that tev and creates its images there. The scheme may be in
// any case, as a URL's is. The IPv6 half runs where the loopback has
// IPv6.
TEST_F(EndToEndTest, TheDisplayStreamsToTheTevItsUrlNames) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  FakeTev ipv4(AF_INET, 0);
  ASSERT_TRUE(ipv4.Listening());
  const Ended to_ipv4 =
      Render("ipv4", scene,
             {
                 "--devices=cpu0",
                 std::format("--display=tev://127.0.0.1:{}", ipv4.Port()),
             })
          ->Wait();
  ASSERT_EQ(to_ipv4.status, 0) << to_ipv4.errors;
  EXPECT_TRUE(ipv4.ReceivedAnImage()) << to_ipv4.errors;
  const Ended upper =
      Render("upper", scene,
             {
                 "--devices=cpu0",
                 std::format("--display=TEV://127.0.0.1:{}", ipv4.Port()),
             })
          ->Wait();
  ASSERT_EQ(upper.status, 0) << upper.errors;
  EXPECT_TRUE(ipv4.ReceivedAnImage()) << upper.errors;

  FakeTev ipv6(AF_INET6, 0);
  if (ipv6.Listening()) {
    const Ended to_ipv6 =
        Render("ipv6", scene,
               {
                   "--devices=cpu0",
                   std::format("--display=tev://[::1]:{}", ipv6.Port()),
               })
            ->Wait();
    ASSERT_EQ(to_ipv6.status, 0) << to_ipv6.errors;
    EXPECT_TRUE(ipv6.ReceivedAnImage()) << to_ipv6.errors;
  }
}

// Without a port, --display streams to tev's own port, 14158. `tev` alone
// streams to the loopback, and tev://<host> to the host it names. The test
// runs where nothing else listens at that port.
TEST_F(EndToEndTest, TheDisplayWithoutAPortStreamsToTevsDefaultPort) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  FakeTev ipv4(AF_INET, 14158);
  if (!ipv4.Listening()) {
    GTEST_SKIP() << "port 14158 of the loopback is taken";
  }
  const Ended alone =
      Render("alone", scene, {"--devices=cpu0", "--display=tev"})->Wait();
  ASSERT_EQ(alone.status, 0) << alone.errors;
  EXPECT_TRUE(ipv4.ReceivedAnImage()) << alone.errors;
  const Ended host =
      Render("host", scene, {"--devices=cpu0", "--display=tev://127.0.0.1"})
          ->Wait();
  ASSERT_EQ(host.status, 0) << host.errors;
  EXPECT_TRUE(ipv4.ReceivedAnImage()) << host.errors;

  FakeTev ipv6(AF_INET6, 14158);
  if (ipv6.Listening()) {
    const Ended ended =
        Render("ipv6", scene, {"--devices=cpu0", "--display=tev://[::1]"})
            ->Wait();
    ASSERT_EQ(ended.status, 0) << ended.errors;
    EXPECT_TRUE(ipv6.ReceivedAnImage()) << ended.errors;
  }
}

// A --display that is not `tev` or tev://<host>[:<port>] is a usage error.
// The error names the valid form. The cases:
//
// - a host after "tev:" alone;
// - a URL with more than a host and a port;
// - a host missing, or an IPv6 host out of brackets;
// - a port that is not a number from 1 to 65535;
// - another scheme.
TEST_F(EndToEndTest, ADisplayThatIsNotATevUrlIsAUsageErrorNamingTheForm) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  for (const std::string_view value : {
           "tev:127.0.0.1",
           "tev:127.0.0.1:9000",
           "tev:[::1]:9000",
           "tev://127.0.0.1/image",
           "tev://127.0.0.1?port=9000",
           "tev://127.0.0.1#image",
           "tev://user@127.0.0.1",
           "tev://",
           "tev://:9000",
           "tev://[]:9000",
           "tev://::1",
           "tev://[::1",
           "tev://[::1]9000",
           "tev://127.0.0.1:",
           "tev://127.0.0.1:port",
           "tev://127.0.0.1:0",
           "tev://127.0.0.1:65536",
           "viewer://127.0.0.1",
           "tevx",
           "tev:/127.0.0.1",
       }) {
    const Ended ended =
        Render("run", scene, {std::format("--display={}", value)})->Wait();
    EXPECT_EQ(ended.status, 2) << value << ": " << ended.errors;
    EXPECT_TRUE(ended.errors.contains("tev://<host>[:<port>]"))
        << value << ": " << ended.errors;
  }
}

// umbra's command for a render node is `join`, and its help shows. Any
// other name, such as `render-node`, is an unknown command, a usage
// error.
TEST_F(EndToEndTest, RenderNodeIsAnUnknownCommand) {
  const Ended help = Umbra({"join", "--help"}, directory_ / "help.log").Wait();
  EXPECT_EQ(help.status, 0) << help.errors;
  const Ended ended = Umbra({"render-node", "--cluster=e2e-unknown"},
                            directory_ / "unknown.log")
                          .Wait();
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains(
      "'render-node' is not an umbra command; see 'umbra --help'"))
      << ended.errors;
}

}  // namespace
}  // namespace umbra::end_to_end
