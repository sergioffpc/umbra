// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// End-to-end tests of the umbra executable (apps/umbra/), each running it as
// a user does, in processes of its own, on a small stage the test writes:
// `umbra render` on one machine, which forks a render node of its own, and a
// coordinator with two render nodes, `umbra join`, that find it by mDNS and
// join it over TCP on the loopback, the same machine's.
//
// A pass computes the same on any CPU device and in any process, and a
// film is a running mean weighted by its counts, so two renders of one
// stage, however their passes were spread over render nodes, give the same
// images up to the rounding of the films' merges. So does a render
// suspended, its frame in progress kept in its checkpoint, then resumed.
//
// The signals a terminal sends go to its whole foreground process group,
// the render node of the fork included: each run here has a process group
// of its own, and the test signals the group, as a terminal does. The
// render node ignores them, so that its coordinator alone decides; one that
// did not would be lost to its coordinator, which says so.
//
// apps/umbra glues the modules together; tests/umbra/ and tests/cpu_check/ test
// the parts it owns beyond the glue, and these test the glue itself, the fork,
// the signals and the command line, against the binary (CONTRIBUTING.md,
// Testing policy).
// Its path comes from the build, as UMBRA_EXECUTABLE, and every process
// inherits the environment umbra requires, which CTest sets.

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
#include <utility>
#include <vector>

#include "umbra/ext/oiio/oiio.h"

// Defined when ThreadSanitizer instruments the build. OpenUSD registers its
// plugins on oneTBB through synchronization TSan cannot see in the
// uninstrumented OpenUSD libraries, so under it every umbra here runs
// OpenUSD's work on one thread, as tests/ext/usd/render_settings_test.cc
// does in process.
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

// A stage of one product, of floats, so that its file holds the floats the
// films folded: a sphere lit by a distant light, seen by a perspective
// camera, each pixel's samples different, at the sphere's edges above all,
// so that every pass counts. The sphere moves over the frames, which the
// product's file names, so that each frame is an image of its own.
// `{frames}`, `{resolution}` and `{samples}` are filled in by StageOf.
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

    def DistantLight "sun"
    {
        float inputs:intensity = 3
        float3 xformOp:rotateXYZ = (-30, 20, 0)
        uniform token[] xformOpOrder = ["xformOp:rotateXYZ"]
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
// of `samples` samples per pixel.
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

// What a process of umbra did: how it ended and what it wrote on stderr.
struct Ended {
  // Its exit status, or 128 plus the signal that ended it.
  int status = -1;
  // Its stderr.
  std::string errors;
};

// The contents of the file at `path`; empty when it cannot be read.
std::string Contents(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::stringstream contents;
  contents << file.rdbuf();
  return contents.str();
}

// A process of umbra, started with its arguments, in a process group of
// its own, its stderr in a file, and its stdout in another when one is
// given; killed, with its group, if the test ends before it does.
class Umbra {
 public:
  // Starts umbra with `arguments`, its stderr in `errors` and its stdout in
  // `output`, unless it is empty.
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

  // Whether the process writes `text` on its stderr within kPatience,
  // looking again every millisecond, so that a test can signal it as soon
  // as it has.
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

  // Waits for the process to end, at most kPatience, and gives how it did;
  // kills it when it takes longer.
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

// Waits until `path` exists, at most kPatience: whether it does.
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

// The name of a network interface with IPv4 multicast, other than the
// loopback, for mDNS: UMBRA_TEST_INTERFACE when it is set; none when the
// machine has none.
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

// The floats of the var `var`, of its channels, read back from the file
// at `file`; empty when it cannot be read.
std::vector<float> VarOf(const std::filesystem::path& file,
                         std::string_view var) {
  const auto parts = ext::oiio::ReadMultipartExr(file.string());
  EXPECT_TRUE(parts.has_value())
      << file << ": " << (parts ? "" : parts.error().message());
  if (!parts.has_value() || parts->empty()) {
    return {};
  }
  const ext::oiio::ExrReadPart& part = parts->front();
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

// Expects the var `var` of the files `rendered` and `reference` to hold
// the same image up to the rounding of the films' merges, and an image, not
// one value everywhere, which any render would match.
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

// A stand-in for tev: a TCP socket listening on the loopback, IPv4's or
// IPv6's, which tells whether a display connected to it and began an image.
// The kernel accepts a connection into the socket's backlog and keeps what
// the display sent, before and after the display closes it, so the test
// reads it once the render has ended.
class FakeTev {
 public:
  // Listens on the loopback of `family`, AF_INET or AF_INET6, at `port`, or
  // at one the system chooses for 0; Listening tells whether it could.
  FakeTev(int family, std::uint16_t port) {
    // Close-on-exec, so that the umbra processes the test spawns do not
    // inherit it.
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

  // Whether it listens: the loopback of its family exists and its port was
  // free.
  [[nodiscard]] bool Listening() const { return socket_ >= 0; }
  // The port it listens at.
  [[nodiscard]] std::uint16_t Port() const { return port_; }

  // Whether a display connected since the last call and its first packet
  // creates an image: after the packet's 4-byte size comes its type, 4 for
  // tev's create-image packet.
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
  // The listening socket; -1 when it could not listen.
  int socket_ = -1;
  // The port it listens at, in host order.
  std::uint16_t port_ = 0;
};

class EndToEndTest : public testing::Test {
 protected:
  void SetUp() override {
#ifdef UMBRA_END_TO_END_TEST_UNDER_TSAN
    // Read by OpenUSD as its libraries load, before it loads its plugins;
    // every umbra spawned inherits it.
    // NOLINTNEXTLINE(concurrency-mt-unsafe): no thread of the test runs yet.
    ASSERT_EQ(setenv("PXR_WORK_THREAD_LIMIT", "1", 1), 0);
#endif
    const auto* info = testing::UnitTest::GetInstance()->current_test_info();
    directory_ = std::filesystem::temp_directory_path() /
                 std::format("umbra-end-to-end-{}-{}", getpid(), info->name());
    std::filesystem::remove_all(directory_);
    std::filesystem::create_directories(directory_);
  }

  void TearDown() override {
    if (!HasFailure()) {
      std::filesystem::remove_all(directory_);
    }
  }

  // Writes `stage` as the scene, and gives its path.
  std::filesystem::path WriteScene(const std::string& stage) {
    const std::filesystem::path scene = directory_ / "scene.usda";
    std::ofstream(scene) << stage;
    return scene;
  }

  // The settings' directory of the scene under `root`, which holds its run
  // directories and its movies.
  [[nodiscard]] std::filesystem::path SettingsOf(std::string_view root) const {
    return directory_ / root / "scene" / "final";
  }

  // The run directory of the scene's frames `frames`, "1-12" or "1-3x2",
  // under `root`.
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

  // `umbra encode <options> <scene>` of the runs under `root`, its stderr
  // in a file named after `root`.
  std::unique_ptr<Umbra> Encode(std::string_view root,
                                const std::filesystem::path& scene,
                                std::vector<std::string> options = {}) {
    std::vector<std::string> arguments{
        "encode", std::format("--root={}", (directory_ / root).string())};
    std::ranges::move(options, std::back_inserter(arguments));
    arguments.push_back(scene.string());
    return std::make_unique<Umbra>(
        std::move(arguments),
        directory_ / std::format("{}-encode-{}.log", root, renders_++));
  }

  // `umbra render <options> <scene>`, writing under `root`, its stderr in
  // a file named after `root`.
  std::unique_ptr<Umbra> Render(std::string_view root,
                                const std::filesystem::path& scene,
                                std::vector<std::string> options) {
    std::vector<std::string> arguments{
        "render", std::format("--root={}", (directory_ / root).string())};
    std::ranges::move(options, std::back_inserter(arguments));
    arguments.push_back(scene.string());
    return std::make_unique<Umbra>(
        std::move(arguments),
        directory_ / std::format("{}-{}.log", root, renders_++));
  }

  // `umbra render --dry-run <options> <scene>` under `root`: how it ended,
  // and its stdout.
  std::pair<Ended, std::string> DryRun(const std::filesystem::path& scene,
                                       std::vector<std::string> options = {}) {
    std::vector<std::string> arguments{
        "render", "--dry-run",
        std::format("--root={}", (directory_ / "run").string())};
    std::ranges::move(options, std::back_inserter(arguments));
    arguments.push_back(scene.string());
    const std::filesystem::path output =
        directory_ / std::format("dry-run-{}.json", renders_);
    Umbra umbra(std::move(arguments),
                directory_ / std::format("dry-run-{}.log", renders_++), output);
    Ended ended = umbra.Wait();
    return {std::move(ended), Contents(output)};
  }

  // `umbra join <options>`, its stderr in a file named after `name`.
  std::unique_ptr<Umbra> Join(std::string_view name,
                              std::vector<std::string> options) {
    std::vector<std::string> arguments{"join"};
    std::ranges::move(options, std::back_inserter(arguments));
    return std::make_unique<Umbra>(std::move(arguments),
                                   directory_ / std::format("{}.log", name));
  }

  // Renders `scene` on a coordinator with no render node of its own, under
  // `root`, with `options`, and two render nodes that join its cluster on
  // `interface`, each on cpu0; gives how the coordinator ended. The render
  // nodes are stopped once it has.
  Ended RenderOnACluster(std::string_view root,
                         const std::filesystem::path& scene,
                         const std::string& interface,
                         std::vector<std::string> options = {}) {
    const std::string cluster = std::format("e2e-{}", getpid());
    std::vector<std::string> coordinator{
        "--devices=none", std::format("--cluster={}", cluster),
        std::format("--interface={}", interface)};
    std::ranges::move(options, std::back_inserter(coordinator));
    auto run = Render(root, scene, coordinator);
    const std::vector<std::string> node{
        std::format("--cluster={}", cluster),
        std::format("--interface={}", interface), "--devices=cpu0"};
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

  std::filesystem::path directory_;
  int renders_ = 0;
};

// `umbra render` on one machine forks a render node of its own, which joins
// its coordinator over the loopback and renders every frame; two such
// renders give the same images. It needs no multicast, so it runs on any
// machine, the one-machine half of the next test, which needs a cluster.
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

// A .usda that references an Alembic file, which OpenUSD's usdAbc plugin
// reads as a layer, renders the archive's geometry as it moves: the quad of
// tests/ext/usd/data/animated.abc slides and stretches over its three time
// codes, so its frames differ.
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

    def DistantLight "sun"
    {{
        float inputs:intensity = 3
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

// P = 1 pass, on D = 2 devices that fit the frame: one sits idle, which the
// hint says, when the frame took long enough to matter.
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
  // A render node that joined after the one pass was rendered took no part
  // in the frame: on a loaded machine it can come too late.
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

// A render suspended by SIGTERM keeps its frame in progress in its
// checkpoint and exits with 75; the same command again resumes it, saying
// so, and renders the images a render never suspended does. The render
// node of the fork ignores the signal.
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

// A checkpoint of a run that has changed since, here its scene, is
// refused: the error names what changed and says to remove the run
// directory, and umbra keeps the checkpoint.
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

// A checkpoint that cannot be read is refused as a usage error that says
// to remove the run directory, and kept.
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

// A run directory that holds files and no checkpoint, a completed run's
// or a user's, is refused before anything renders: the error names it and
// says to remove it, and every file in it stays. Once it is removed, the
// same command renders again.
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

// What the run directory holds decides what a run does: no option says it.
TEST_F(EndToEndTest, TheRunDirectoryOptionsAreUnknown) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  for (const std::string_view option :
       {"--overwrite", "--resume", "--stats", "--no-checkpoint",
        "--checkpoint-interval=10m"}) {
    const Ended ended = Render("run", scene, {std::string(option)})->Wait();
    EXPECT_EQ(ended.status, 2) << option << ": " << ended.errors;
    EXPECT_TRUE(ended.errors.contains("unknown option"))
        << option << ": " << ended.errors;
  }
  EXPECT_FALSE(std::filesystem::exists(SettingsOf("run")));
}

// A render cancelled by Ctrl-C, confirmed by a second within 5 s, exits
// with 130 and leaves no checkpoint; the first only asks, off a terminal
// in a log line. The render node of the fork ignores the signal.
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

// One Ctrl-C cancels nothing: a suspend that follows still suspends, and
// says how to resume. Once it suspends, a Ctrl-C or another SIGTERM changes
// nothing, and says that only Ctrl-\ ends umbra at once. Each signal waits
// for the line that says the one before was taken: signals pending at once
// are delivered lowest number first, SIGINT before SIGTERM, and two of a
// kind are one.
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

// Two tasks of a render farm, each rendering frames of their own of one
// scene and settings under one root, as on a shared disk, run at once:
// each writes into a run directory of its own frames, with its report of
// one file per frame, and `umbra encode` joins their frames into one movie
// beside them.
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
    EXPECT_TRUE(stats.starts_with("{\"schema\":3,")) << stats;
    EXPECT_TRUE(stats.contains(std::format("\"frame\":{},", frame))) << stats;
    EXPECT_TRUE(stats.ends_with("}\n")) << stats;
  }
  for (const std::string_view frames : {"1-2", "3-4"}) {
    EXPECT_FALSE(std::filesystem::exists(RunOf("farm", frames) / "checkpoint"));
    EXPECT_FALSE(
        std::filesystem::exists(RunOf("farm", frames) / "stats.jsonl"));
  }

  const Ended encoded = Encode("farm", scene)->Wait();
  ASSERT_EQ(encoded.status, 0) << encoded.errors;
  EXPECT_TRUE(encoded.errors.contains("4 frames")) << encoded.errors;
  EXPECT_TRUE(std::filesystem::exists(SettingsOf("farm") / "beauty.mp4"));
}

// A run without --frames renders the stage's time codes into their run
// directory, and --step names itself after them.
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

// `umbra encode` never makes a movie of a frame two runs both hold, nor
// of frames with a hole: it names the frames and the run directories.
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

// `umbra encode` never replaces a movie: with one product's movie beside
// the run directories, it names that movie, says to delete it, and writes
// no movie of any product; once it is deleted, it writes them all.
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

// `umbra encode` takes no --overwrite: it never replaces a movie.
TEST_F(EndToEndTest, EncodeHasNoOverwriteOption) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Encode("run", scene, {"--overwrite"})->Wait();
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("unknown option '--overwrite'"))
      << ended.errors;
}

TEST_F(EndToEndTest, DevicesNoneWithoutAClusterIsAUsageError) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {"--devices=none"})->Wait();
  EXPECT_EQ(ended.status, 2);
  EXPECT_TRUE(ended.errors.contains(
      "--devices=none needs --cluster: without devices of its own, the "
      "coordinator renders only with render nodes that join it"))
      << ended.errors;
}

// --dry-run checks a render without rendering it, and prints what it
// would render: the version of its fields, which penumbra checks, the
// scene, the settings, their directory and the frames. It creates nothing,
// not even the root.
TEST_F(EndToEndTest, ADryRunPrintsWhatItWouldRenderAndWritesNothing) {
  const auto scene = WriteScene(StageOf(6, 24, 16, 8));
  const auto [ended, output] =
      DryRun(scene, {"--frames=2..6", "--step=2", "--devices=cpu99"});
  EXPECT_EQ(ended.status, 0) << ended.errors;
  EXPECT_EQ(output, std::format("{{\"schema\":1,\"scene\":\"scene\","
                                "\"settings\":\"final\","
                                "\"directory\":\"{}\",\"frames\":[2.0,4.0,"
                                "6.0]}}\n",
                                SettingsOf("run").string()));
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// Without --frames, a dry run gives the stage's range.
TEST_F(EndToEndTest, ADryRunWithoutFramesGivesTheStagesRange) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  const auto [ended, output] = DryRun(scene);
  EXPECT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(output.contains("\"frames\":[1.0,2.0,3.0]")) << output;
}

// A dry run refuses what a render refuses, with its message and 2.
TEST_F(EndToEndTest, ADryRunRefusesSettingsThatAreNotThere) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  const auto [ended, output] = DryRun(scene, {"--settings=/Render/draft"});
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("/Render/draft")) << ended.errors;
  EXPECT_TRUE(output.empty()) << output;
}

// Over several frames, a product whose name has no frame token would write
// each frame over the last: a dry run refuses it, as a render does.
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

// The render node of the fork would refuse it, and never join: the
// coordinator, which would wait for it, refuses it first.
TEST_F(EndToEndTest, ADeviceThatIsNoneOfTheMachinesIsAUsageError) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {"--devices=cpu99"})->Wait();
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("cpu99")) << ended.errors;
}

// The coordinator chooses each render node's film interval: the option
// that set it is gone, unknown like any other.
TEST_F(EndToEndTest, TheFilmIntervalIsNoOption) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {"--film-interval=1,30"})->Wait();
  EXPECT_EQ(ended.status, 2) << ended.errors;
  EXPECT_TRUE(ended.errors.contains("unknown option '--film-interval'"))
      << ended.errors;
}

// The render node of the fork holds its coordinator's cluster token, here
// of UMBRA_CLUSTER_TOKEN, which it inherits: it proves it, and joins.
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

// A token file that others than its owner may read is a usage error, which
// says how to fix it; so is a token too short to be one.
TEST_F(EndToEndTest, ATokenFileOthersCanReadIsAUsageError) {
  const std::filesystem::path file = directory_ / "token";
  std::ofstream(file) << "3f6c1a9e0b7d4e2f8a5c6b1d9e0f7a3c\n";
  std::filesystem::permissions(file, std::filesystem::perms::owner_read |
                                         std::filesystem::perms::owner_write |
                                         std::filesystem::perms::group_read);
  const std::vector<std::string> options{
      "--cluster=e2e-token",
      std::format("--cluster-token-file={}", file.string())};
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

// --display names the tev to stream to by a URL, tev://<host>:<port>, an
// IPv6 host in brackets: umbra connects to it and creates its images
// there. Its scheme is in any case, as a URL's is. The IPv6 half runs where
// the loopback has IPv6.
TEST_F(EndToEndTest, TheDisplayStreamsToTheTevItsUrlNames) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  FakeTev ipv4(AF_INET, 0);
  ASSERT_TRUE(ipv4.Listening());
  const Ended to_ipv4 =
      Render("ipv4", scene,
             {"--devices=cpu0",
              std::format("--display=tev://127.0.0.1:{}", ipv4.Port())})
          ->Wait();
  ASSERT_EQ(to_ipv4.status, 0) << to_ipv4.errors;
  EXPECT_TRUE(ipv4.ReceivedAnImage()) << to_ipv4.errors;
  const Ended upper =
      Render("upper", scene,
             {"--devices=cpu0",
              std::format("--display=TEV://127.0.0.1:{}", ipv4.Port())})
          ->Wait();
  ASSERT_EQ(upper.status, 0) << upper.errors;
  EXPECT_TRUE(ipv4.ReceivedAnImage()) << upper.errors;

  FakeTev ipv6(AF_INET6, 0);
  if (ipv6.Listening()) {
    const Ended to_ipv6 =
        Render("ipv6", scene,
               {"--devices=cpu0",
                std::format("--display=tev://[::1]:{}", ipv6.Port())})
            ->Wait();
    ASSERT_EQ(to_ipv6.status, 0) << to_ipv6.errors;
    EXPECT_TRUE(ipv6.ReceivedAnImage()) << to_ipv6.errors;
  }
}

// Without a port, --display streams to tev's own, 14158: `tev` alone on the
// loopback, tev://<host> on the host it names. It runs where nothing else
// listens at that port.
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

// A --display that is not `tev` or tev://<host>[:<port>] is a usage error
// that names the valid form: a host after "tev:" alone, a URL with more
// than a host and a port, a host missing or an IPv6 one out of brackets, a
// port that is not a number from 1 to 65535, another scheme.
TEST_F(EndToEndTest, ADisplayThatIsNotATevUrlIsAUsageErrorNamingTheForm) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  for (const std::string_view value : {"tev:127.0.0.1",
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
                                       "tev:/127.0.0.1"}) {
    const Ended ended =
        Render("run", scene, {std::format("--display={}", value)})->Wait();
    EXPECT_EQ(ended.status, 2) << value << ": " << ended.errors;
    EXPECT_TRUE(ended.errors.contains("tev://<host>[:<port>]"))
        << value << ": " << ended.errors;
  }
}

// umbra's command for a render node is `join`, whose help shows; any other
// name, as `render-node`, is an unknown command: a usage error.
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
