// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// End-to-end tests of the umbra executable (apps/umbra/). Each test runs umbra
// as a user does, in a process of its own, and then looks at what the user
// would see: the exit status, the messages, and the files that umbra wrote.
//
// What they add. The tests of each module check its parts. The executable puts
// the parts together: it reads the command line, starts processes, and answers
// signals. Only a run of the whole executable shows that this works
// (CONTRIBUTING.md, Testing policy). tests/umbra/ and tests/cpu_check/ test the
// few parts that apps/umbra has of its own.
//
// Two kinds of process render. The coordinator node directs a render: it hands
// out the work, puts the results together, and writes the images. A render node
// does the work (include/umbra/coordinator/run/coordinator_node.h). The tests
// set them up in two ways:
//
//   one machine:  umbra render ──fork──▶ its own render node
//
//                                      ┌── umbra join, a render node
//   a cluster:    umbra render ◀──TCP──┤
//                                      └── umbra join, a render node
//
// - On one machine, `umbra render` starts a render node of its own, with fork.
// - On a cluster, `umbra render` starts none, and two `umbra join` come to it.
//   They find it by mDNS, a way to ask a network for a name
//   (include/umbra/network/discovery/announcer.h). Here all three run on this
//   machine.
//
// Comparing images. Two renders of one stage give the same image, however the
// render nodes share the work. The work is cut into sample passes, one sample
// of every pixel each, and a pass gives the same samples in any process. A
// pixel is the mean of its samples. The mean is computed in another order in
// each run, so its last digits differ
// (include/umbra/contract/film/host_film.h). The tests allow for that. A render
// that is suspended and then resumed also gives the same image. Its checkpoint,
// a file, keeps the frame in progress
// (include/umbra/coordinator/checkpoint/checkpoint.h).
//
// Signals. A signal is a short message from the operating system to a process.
// Ctrl-C in a terminal sends one to every process of the command that runs
// there, its process group. That includes the render node that `umbra render`
// started. So each umbra here has a process group of its own, and a test
// signals the whole group. The render node must ignore the signal, and leave
// the decision to its coordinator node. If it did not, it would end on its own,
// and the coordinator node would report that it lost a render node.
//
// The build gives the path of the executable as UMBRA_EXECUTABLE. Every process
// inherits the environment that umbra requires, which CTest sets.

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
#include <variant>
#include <vector>

#include "umbra/base/bridge/json/json.h"
#include "umbra/base/bridge/oiio/oiio.h"
#include "umbra/base/core/build.h"

// Defined when the build has ThreadSanitizer, the tool that looks for errors
// between threads. OpenUSD registers its plugins on the threads of oneTBB. The
// OpenUSD libraries are not built with ThreadSanitizer, so it cannot see how
// those threads wait for one another. It would report errors that are none. So
// under ThreadSanitizer, every umbra here runs OpenUSD's work on one thread.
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

// A stage that renders one image per frame. A spherical lamp lights a sphere,
// and a camera sees it. Three choices make the image a good test:
//
// - The samples of a pixel differ, above all at the sphere's edge. So the image
//   changes when a pass is missing, or counts twice.
// - The sphere moves from frame to frame, so each frame is an image of its own.
// - The image is stored in floats, so the file holds the values that were
//   computed, not rounded further.
//
// The stage turns path guiding off. A guided frame first learns a guiding
// field from passes of its own, then renders guided, which costs several times
// an unguided frame. Under the sanitizers, that cost would take a render past
// kPatience. These tests check what the executable puts together, not
// guiding, which tests/coordinator/run/frame_learning_test.cc and the renders
// of the reference scenes (tests/references/) check. A coordinator node with
// no render node of its own also renders no guided stage, so an unguided
// stage lets one machine and such a cluster render the same images.
//
// The product's file name holds the frame. StageOf fills in `{frames}`,
// `{resolution}` and `{samples}`.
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
        bool umbra:pathGuiding = false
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

// `stage`, a stage of StageOf, with a second product, `plate`, beside
// `beauty`. Its movie is scene-plate.mp4.
std::string TwoProducts(std::string stage) {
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
  return stage;
}

// `stage`, a stage of StageOf, whose product `beauty` has an albedo and a
// normal var too, which `umbra denoise` reads beside the color.
std::string Denoisable(std::string stage) {
  const auto replace = [&stage](std::string_view text, std::string_view with) {
    stage.replace(stage.find(text), text.size(), with);
  };
  replace("rel orderedVars = [</Render/color>, </Render/depth>]",
          "rel orderedVars = [</Render/color>, </Render/albedo>, "
          "</Render/normal>, </Render/depth>]");
  replace(R"(    def RenderVar "depth")", R"(    def RenderVar "albedo"
    {
        uniform string sourceName = "albedo"
    }

    def RenderVar "normal"
    {
        uniform string sourceName = "normal"
    }

    def RenderVar "depth")");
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

// The name of a network interface for mDNS. mDNS asks every machine of a
// network at once, by multicast. So the interface needs IPv4 multicast, and is
// not the loopback, which reaches this machine alone. UMBRA_TEST_INTERFACE
// names it when it is set. Returns none when the machine has no such interface.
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

// Expects the render var `var`, such as the color, to hold the same image in
// `rendered` and in `reference`, up to the rounding of the means. Also expects
// the image to vary from pixel to pixel. One value everywhere could match by
// accident.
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

// A stand-in for tev, the image viewer that `--display` streams a render to. It
// is a TCP socket that listens on the loopback, over IPv4 or IPv6. It tells
// whether umbra connected and began an image.
//
// The test need not answer while umbra renders. The kernel accepts the
// connection on its own, and keeps what umbra sent, even after umbra closes the
// connection. So the test reads it once the render has ended.
class FakeTev {
 public:
  // Listens on the loopback of `family`, AF_INET or AF_INET6, at `port`.
  // A `port` of 0 lets the system choose one. Listening tells whether it
  // could.
  FakeTev(int family, std::uint16_t port) {
    // SOCK_CLOEXEC keeps the socket from the umbra processes that the test
    // starts.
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

// The checkpoints in the run directory `directory`: the files named
// `checkpoint`, or `checkpoint.<frame>`.
std::vector<std::filesystem::path> CheckpointsIn(
    const std::filesystem::path& directory) {
  std::vector<std::filesystem::path> found;
  for (const auto& entry : std::filesystem::directory_iterator(directory)) {
    if (entry.path().filename().string().starts_with("checkpoint")) {
      found.push_back(entry.path());
    }
  }
  return found;
}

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

  // Runs `umbra <command> --dry-run <options> <scene>` on the runs under
  // `root`, for `umbra encode` and `umbra denoise`. Returns how it ended, and
  // its stdout.
  std::pair<Ended, std::string> DryRunOf(
      const std::string& command, std::string_view root,
      const std::filesystem::path& scene,
      std::vector<std::string> options = {}) {
    std::vector<std::string> arguments{
        command,
        "--dry-run",
        std::format("--root={}", (directory_ / root).string()),
    };
    std::ranges::move(options, std::back_inserter(arguments));
    arguments.push_back(scene.string());
    const std::filesystem::path output =
        directory_ / std::format("{}-dry-run-{}.json", command, renders_);
    Umbra umbra(
        std::move(arguments),
        directory_ / std::format("{}-dry-run-{}.log", command, renders_++),
        output);
    Ended ended = umbra.Wait();
    return {std::move(ended), Contents(output)};
  }

  // Runs `umbra encode --dry-run <options> <scene>` on the runs under `root`.
  // Returns how it ended, and its stdout.
  std::pair<Ended, std::string> EncodeDryRun(
      std::string_view root, const std::filesystem::path& scene,
      std::vector<std::string> options = {}) {
    return DryRunOf("encode", root, scene, std::move(options));
  }

  // Starts `umbra denoise <scene>` on the runs under `root`. Its stderr goes
  // to a file named after `root`.
  std::unique_ptr<Umbra> Denoise(std::string_view root,
                                 const std::filesystem::path& scene) {
    return std::make_unique<Umbra>(
        std::vector<std::string>{
            "denoise",
            std::format("--root={}", (directory_ / root).string()),
            scene.string(),
        },
        directory_ / std::format("{}-denoise-{}.log", root, renders_++));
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

  // Whether the machine has a GPU that umbra can use, as `umbra devices` lists
  // it: by a name such as gpu0, at the start of a line. The line "gpu   none"
  // stands for no GPU.
  bool HasGpu() {
    const std::filesystem::path output =
        directory_ / std::format("devices-{}.txt", renders_);
    Umbra umbra({"devices"},
                directory_ / std::format("devices-{}.log", renders_++), output);
    EXPECT_EQ(umbra.Wait().status, 0);
    const std::string listed = "\n" + Contents(output);
    constexpr std::string_view kName = "\ngpu";
    for (std::size_t at = listed.find(kName); at != std::string::npos;
         at = listed.find(kName, at + 1)) {
      const char next = listed.at(at + kName.size());
      if (next >= '0' && next <= '9') {
        return true;
      }
    }
    return false;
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

  // Renders `scene` under `root` with `options`, on a cluster. The coordinator
  // node has no render node of its own. Two render nodes join its cluster on
  // `interface`, each with the device cpu0. Once the coordinator node ends, the
  // test stops both with SIGTERM, and expects them to exit with 0. Returns how
  // the coordinator node ended.
  Ended RenderOnACluster(std::string_view root,
                         const std::filesystem::path& scene,
                         const std::string& interface,
                         std::vector<std::string> options = {}) {
    const std::string cluster = std::format("e2e-{}", getpid());
    std::vector<std::string> coordinator_node{
        "--devices=none,cpu",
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

// `umbra render` on one machine renders every frame, with the render node that
// it starts itself. That render node joins it over the loopback. Two such
// renders give the same images. This test needs no multicast, so it runs on any
// machine. OneMachineAndAClusterRenderTheSameImages needs it for its cluster.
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

// A .usda that references an Alembic file, another format for animated
// geometry, renders that geometry as it moves. OpenUSD reads the file through
// its plugin usdAbc. The case is the quad of
// tests/base/bridge/usd/data/animated.abc, which slides and stretches over its
// three time codes. So the first and the last frame differ.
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

// A cluster renders the same images as one machine. The case renders the stage
// with `umbra render` alone. Then it renders the stage again on a coordinator
// node with two render nodes, which find it by mDNS. Each image is 160 × 128
// pixels, so two zones, which the render nodes share. The color and the depth
// match, in each frame. Both render unguided, as the stage says (kStage). The
// test skips on a machine with no multicast interface.
TEST_F(EndToEndTest, OneMachineAndAClusterRenderTheSameImages) {
  const auto interface = MulticastInterface();
  if (!interface.has_value()) {
    GTEST_SKIP() << "no interface with multicast for mDNS";
  }
  const auto scene = WriteScene(StageOf(2, 160, 128, 8));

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

// umbra gives the too-few-passes hint when a frame has fewer passes than
// devices to render them. One device renders a pass alone, so the others have
// nothing to do. The case has 1 pass for 2 devices, so one of them is idle.
//
// The hint fires only when the frame took at least 1 s to render. On a fast
// machine it takes less. Then the test expects no hint, and skips. It also
// skips when a render node joined too late to take part in the frame.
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

// A render that is suspended and resumed gives the same images as one that
// never stopped. SIGTERM suspends the render: it exits with 75, and keeps the
// frame in progress in its checkpoint. The render node that it started ignores
// the signal, so no render node is lost. The same command again resumes the
// run, says so, and renders the frames that are left.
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
  EXPECT_EQ(CheckpointsIn(RunOf("run", "1-12")).size(), 1U);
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
  EXPECT_TRUE(CheckpointsIn(RunOf("run", "1-12")).empty());
  for (int frame = 1; frame <= kFrames; ++frame) {
    ExpectSameImage(FrameOf("run", "1-12", frame),
                    FrameOf("reference", "1-12", frame), "color");
    EXPECT_TRUE(std::filesystem::exists(RunOf("run", "1-12") /
                                        std::format("stats.{:04}.json", frame)))
        << frame;
  }
}

// A sequence is reviewed with noise before the rest of it renders. The case has
// 3 frames of 8 passes:
//
// 1. A render to pass 4 exits with 3. Each frame has its checkpoint and its
//    image. The same render again has nothing to do, and ends the same way.
// 2. An encode makes a movie of those images, under the name of the final
//    movie, and warns that the frames are not finished.
// 3. The render without the option goes on and exits with 0. Its images are
//    those of a run that never stopped, and no checkpoint is left.
// 4. An encode refuses the movie that is there. With --overwrite, it makes the
//    final movie in its place.
TEST_F(EndToEndTest, ASequenceIsReviewedAtAPassAndThenFinished) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  const Ended reference =
      Render("reference", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(reference.status, 0) << reference.errors;

  for (int time = 0; time < 2; ++time) {
    const Ended review =
        Render("run", scene, {"--devices=cpu0", "--to-pass=4"})->Wait();
    ASSERT_EQ(review.status, 3) << review.errors;
    EXPECT_TRUE(review.errors.contains("Every frame reached pass 4"))
        << review.errors;
    // The second time, every checkpoint is there already.
    EXPECT_EQ(review.errors.contains(
                  "The checkpoints of the 3 frames left unfinished may take up "
                  "to"),
              time == 0)
        << review.errors;
    EXPECT_TRUE(review.errors.contains(
        "running the same command without --to-pass renders the rest"))
        << review.errors;
    // The second time, the run ends before the render node joins. That is no
    // loss.
    EXPECT_FALSE(review.errors.contains("Lost ")) << review.errors;
  }
  EXPECT_EQ(CheckpointsIn(RunOf("run", "1-3")).size(), 3U);
  for (int frame = 1; frame <= 3; ++frame) {
    EXPECT_TRUE(std::filesystem::exists(FrameOf("run", "1-3", frame)));
  }

  const Ended noisy = Encode("run", scene)->Wait();
  ASSERT_EQ(noisy.status, 0) << noisy.errors;
  EXPECT_TRUE(noisy.errors.contains("3 frames are not finished"))
      << noisy.errors;
  const std::filesystem::path movie = SettingsOf("run") / "scene-beauty.mp4";
  EXPECT_TRUE(std::filesystem::exists(movie));
  const std::string review_movie = Contents(movie);

  const Ended finished = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(finished.status, 0) << finished.errors;
  EXPECT_TRUE(CheckpointsIn(RunOf("run", "1-3")).empty());
  for (int frame = 1; frame <= 3; ++frame) {
    ExpectSameImage(FrameOf("run", "1-3", frame),
                    FrameOf("reference", "1-3", frame), "color");
  }
  const Ended again = Encode("run", scene)->Wait();
  EXPECT_EQ(again.status, 2) << again.errors;
  EXPECT_TRUE(again.errors.contains("give --overwrite to replace it"))
      << again.errors;
  EXPECT_EQ(Contents(movie), review_movie);
  const Ended final_movie = Encode("run", scene, {"--overwrite"})->Wait();
  ASSERT_EQ(final_movie.status, 0) << final_movie.errors;
  EXPECT_FALSE(final_movie.errors.contains("not finished"))
      << final_movie.errors;
  EXPECT_NE(Contents(movie), review_movie);
}

// An image of several zones, reviewed at a pass that ends no step, then
// finished, is the image of a run that never stopped. The image is 160 × 128
// pixels: 80 image tiles, so two zones. The render to pass 20 stops every
// image tile at pass 20, 4 passes into its second step of 16. The render
// without the option goes on from there, to pass 40.
TEST_F(EndToEndTest,
       AnImageOfSeveralZonesReviewedAtAPassThenFinishedIsTheSame) {
  const auto scene = WriteScene(StageOf(1, 160, 128, 40));
  const Ended reference =
      Render("reference", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(reference.status, 0) << reference.errors;

  const Ended review =
      Render("run", scene, {"--devices=cpu0", "--to-pass=20"})->Wait();
  ASSERT_EQ(review.status, 3) << review.errors;
  EXPECT_TRUE(review.errors.contains("Every frame reached pass 20"))
      << review.errors;
  const Ended finished = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(finished.status, 0) << finished.errors;
  EXPECT_TRUE(CheckpointsIn(RunOf("run", "1-1")).empty());
  ExpectSameImage(FrameOf("run", "1-1", 1), FrameOf("reference", "1-1", 1),
                  "color");
}

// A render of images of several zones, suspended in the middle of a frame,
// resumes to the same images. Each image is 160 × 128 pixels, so two zones.
// The render is suspended once it shows the progress of frame 2, so its image
// tiles have reached other passes. The resumed render hands out only the
// passes that the checkpoint lacks.
//
// Each pixel takes 32 samples: two steps of 16 passes, so the suspend can
// leave an image tile between its steps. The samples are few enough that each
// render of the 2 frames ends well within kPatience under the sanitizers.
TEST_F(EndToEndTest, ARenderOfSeveralZonesSuspendedMidFrameResumesTheSame) {
  constexpr int kFrames = 2;
  const auto scene = WriteScene(StageOf(kFrames, 160, 128, 32));
  const Ended reference = Render("reference", scene, {})->Wait();
  ASSERT_EQ(reference.status, 0) << reference.errors;

  auto run = Render("run", scene, {});
  ASSERT_TRUE(
      run->HasWritten(std::format("{}: ", FrameOf("run", "1-2", 2).string())));
  run->Signal(SIGTERM);
  const Ended suspended = run->Wait();
  if (suspended.status == 0) {
    GTEST_SKIP() << "the render ended before the suspend";
  }
  ASSERT_EQ(suspended.status, 75) << suspended.errors;
  const Ended resumed = Render("run", scene, {})->Wait();
  ASSERT_EQ(resumed.status, 0) << resumed.errors;
  EXPECT_TRUE(resumed.errors.contains("from its checkpoint, at frame 2"))
      << resumed.errors;
  EXPECT_TRUE(CheckpointsIn(RunOf("run", "1-2")).empty());
  for (int frame = 1; frame <= kFrames; ++frame) {
    ExpectSameImage(FrameOf("run", "1-2", frame),
                    FrameOf("reference", "1-2", frame), "color");
  }
}

// --to-pass takes a whole number from 1 on. Anything else is a usage error, and
// nothing is written.
TEST_F(EndToEndTest, AToPassThatIsNoPassIsAUsageError) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  for (const std::string_view pass : {"0", "-1", "1.5", "all", ""}) {
    const Ended ended =
        Render("run", scene, {std::format("--to-pass={}", pass)})->Wait();
    EXPECT_EQ(ended.status, 2) << pass << ": " << ended.errors;
    EXPECT_TRUE(ended.errors.contains("--to-pass")) << ended.errors;
  }
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// umbra refuses to resume a run whose scene has changed, since the frame in
// progress would mix two scenes. It keeps the checkpoint. In the case, the
// scene asks for fewer samples than before. The error says that it changed, and
// to remove the run directory to render again.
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
  EXPECT_EQ(CheckpointsIn(RunOf("run", "1-12")).size(), 1U);
}

// umbra refuses a checkpoint that it cannot read, and keeps it. The case is a
// file of text in its place. The error says to remove the run directory.
TEST_F(EndToEndTest, ACorruptCheckpointIsRefusedAndKept) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const std::filesystem::path directory = RunOf("run", "1-1");
  std::filesystem::create_directories(directory);
  std::ofstream(directory / "checkpoint.0001") << "not an OpenEXR file";

  const Ended refused = Render("run", scene, {"--devices=cpu0"})->Wait();
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains("the checkpoint cannot be resumed"))
      << refused.errors;
  EXPECT_TRUE(refused.errors.contains(
      std::format("remove '{}' to render again", directory.string())))
      << refused.errors;
  EXPECT_TRUE(std::filesystem::exists(directory / "checkpoint.0001"));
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

// A device's stats count the rays that it traced, by kind. The case is a ball
// lit by a lamp, which needs all three kinds: from the camera, from the ball
// onward as light bounces, and toward the lamp. There is one ray from the
// camera per sample.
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

// umbra never writes over the files of a finished run. It refuses a run
// directory that holds files and no checkpoint, before anything renders. In the
// case, the files are those of a completed run and one of the user's. The error
// names the run directory and says to remove it. Every file stays. Once the
// user removes the run directory, the same command renders again.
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

// What the run directory holds decides what a run does, so umbra has no option
// for it (docs/adr/0039-a-run-directorys-contents-decide-what-a-run-does.md).
// The cases are options that a user may expect, such as --overwrite and
// --resume. Each is an unknown option, and nothing is written.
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

// A cancelled render exits with 130, and writes nothing more. Ctrl-C is the
// signal SIGINT. The first one only asks the user to confirm, with a line in
// the log when there is no terminal. The second one within 5 s cancels. The
// render node that umbra started ignores both.
TEST_F(EndToEndTest, ACancelledRenderWritesNothingMore) {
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
  EXPECT_TRUE(CheckpointsIn(RunOf("run", "1-12")).empty());
  EXPECT_FALSE(cancelled.errors.contains("Lost render node"))
      << cancelled.errors;
}

// One Ctrl-C cancels nothing, and once a run suspends, later signals change
// nothing. The case sends a Ctrl-C, and then SIGTERM, which suspends the run
// all the same. Then it sends another Ctrl-C and another SIGTERM. For those,
// umbra says that only Ctrl-\ ends it at once.
//
// The test waits for umbra's answer to one signal before it sends the next.
// Linux hands out signals that wait together by their number, the lowest first,
// and SIGINT comes before SIGTERM. Two of one kind that wait together count as
// one. So signals sent in a row could arrive in another order, or be one fewer.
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
  EXPECT_EQ(CheckpointsIn(RunOf("run", "1-24")).size(), 1U);
}

// Two tasks of a render farm can share one shot. A farm cuts a render into
// tasks, which run at once on several machines and write to one shared disk. In
// the case, each of two renders takes its own frames of one scene, under one
// root. Each writes into a run directory named after its frames, with one stats
// file per frame. Then `umbra encode` joins the frames of both into one movie.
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
    EXPECT_TRUE(CheckpointsIn(RunOf("farm", frames)).empty());
    EXPECT_FALSE(
        std::filesystem::exists(RunOf("farm", frames) / "stats.jsonl"));
  }

  const Ended encoded =
      Encode("farm", scene, {"--render-settings=final"})->Wait();
  ASSERT_EQ(encoded.status, 0) << encoded.errors;
  EXPECT_TRUE(encoded.errors.contains("4 frames")) << encoded.errors;
  EXPECT_TRUE(std::filesystem::exists(SettingsOf("farm") / "scene-beauty.mp4"));
}

// Every image of a run lies in its run directory. A productName that leads out
// of it, as an absolute path or through "..", is a usage error for a render, a
// dry run and an encode. The error names the product. Nothing is created, in
// the root or where the name leads. A name with a directory that it leaves
// again stays inside, and renders and encodes.
TEST_F(EndToEndTest, AProductThatLeadsOutOfTheRunDirectoryIsRefused) {
  const std::string stage = StageOf(2, 24, 16, 8);
  constexpr std::string_view kName = "beauty.$F4.exr";
  const auto named = [&](const std::string& name) {
    std::string renamed = stage;
    renamed.replace(renamed.find(kName), kName.size(), name);
    return WriteScene(renamed);
  };
  const std::filesystem::path outside = directory_ / "outside";

  for (const std::string& name :
       {(outside / kName).string(),
        std::string("../../../../outside/") + std::string(kName)}) {
    const auto scene = named(name);
    const auto [planned, line] = DryRun(scene);
    for (const Ended& ended : {Render("run", scene, {"--devices=cpu0"})->Wait(),
                               planned, Encode("run", scene)->Wait()}) {
      EXPECT_EQ(ended.status, 2) << ended.errors;
      EXPECT_TRUE(ended.errors.contains("leads out of the run directory"))
          << ended.errors;
      EXPECT_TRUE(ended.errors.contains(name)) << ended.errors;
    }
    EXPECT_EQ(line, "");
    EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
    EXPECT_FALSE(std::filesystem::exists(outside));
  }

  const auto scene = named("a/../color/beauty.$F4.exr");
  const Ended rendered = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(rendered.status, 0) << rendered.errors;
  EXPECT_TRUE(std::filesystem::exists(RunOf("run", "1-2") / "color" /
                                      "beauty.0002.exr"));
  EXPECT_FALSE(std::filesystem::exists(RunOf("run", "1-2") / "a"));
  const Ended encoded = Encode("run", scene)->Wait();
  ASSERT_EQ(encoded.status, 0) << encoded.errors;
  EXPECT_TRUE(std::filesystem::exists(SettingsOf("run") / "color" /
                                      "scene-beauty.mp4"));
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

// A crop renders the pixels of the whole frame. The case renders a frame of
// 80 × 48 pixels whole, then the crop 37x21+13+7, which lines up with no
// image tile and no block of 8 × 8. The crop's file keeps the whole image as
// its display window, and the crop as its data window. Each of its pixels holds
// the color and the depth that the pixel has in the whole frame, up to the
// rounding of the means. The crop writes into a run directory of its own, and
// names no command of umbra stats, which leaves crops out.
TEST_F(EndToEndTest, ACropRendersThePixelsOfTheWholeFrame) {
  const auto scene = WriteScene(StageOf(1, 80, 48, 8));
  const Ended whole = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(whole.status, 0) << whole.errors;
  const Ended cropped =
      Render("run", scene, {"--devices=cpu0", "--crop=37x21+13+7"})->Wait();
  ASSERT_EQ(cropped.status, 0) << cropped.errors;
  // umbra stats leaves the crop out, so the crop names no stats command.
  EXPECT_FALSE(cropped.errors.contains("Stats: ")) << cropped.errors;

  const auto full =
      base::bridge::oiio::ReadMultipartExr(FrameOf("run", "1-1", 1).string());
  const auto crop = base::bridge::oiio::ReadMultipartExr(
      FrameOf("run", "1-1.crop-37x21+13+7", 1).string());
  ASSERT_TRUE(full.has_value() && crop.has_value());
  const base::bridge::oiio::ExrReadPart& whole_part = full->front();
  const base::bridge::oiio::ExrReadPart& crop_part = crop->front();
  EXPECT_EQ(crop_part.resolution, (std::array<std::int32_t, 2>{80, 48}));
  EXPECT_EQ(crop_part.data_origin, (std::array<std::int32_t, 2>{13, 7}));
  EXPECT_EQ(crop_part.data_size, (std::array<std::int32_t, 2>{37, 21}));
  ASSERT_EQ(crop_part.channels, whole_part.channels);
  const std::size_t channels = crop_part.channels.size();
  ASSERT_EQ(crop_part.pixels.size(), std::size_t{37 * 21} * channels);
  float least = 0.0F;
  float most = 0.0F;
  for (std::size_t row = 0; row < 21; ++row) {
    for (std::size_t column = 0; column < 37; ++column) {
      for (std::size_t channel = 0; channel < channels; ++channel) {
        const float expected = whole_part.pixels.at(
            ((((row + 7) * 80) + column + 13) * channels) + channel);
        const float written =
            crop_part.pixels.at((((row * 37) + column) * channels) + channel);
        const float tolerance = 1e-4F * std::max(1.0F, std::abs(expected));
        ASSERT_NEAR(written, expected, tolerance)
            << crop_part.channels.at(channel) << " at (" << column + 13 << ", "
            << row + 7 << ")";
        least = std::min(least, expected);
        most = std::max(most, expected);
      }
    }
  }
  EXPECT_GT(most - least, 0.1F) << "the crop is flat";
}

// A crop that is no WxH+X+Y, or that leaves the image without a pixel, is a
// usage error, with and without --dry-run. The message says the form, or names
// the crop and the resolution. Nothing renders: no run directory is made.
TEST_F(EndToEndTest, ACropThatIsNoCropOrMissesTheImageIsAUsageError) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"--crop=8,8,4,4", "give WxH+X+Y"},
      {"--crop=0x4+0+0", "at least 1"},
      {"--crop=4x4+24+0",
       "the crop 4x4+24+0 holds no pixel of any of their products, in their "
       "24x16 image"},
  };
  for (const auto& [option, message] : cases) {
    const auto [dry, output] = DryRun(scene, {option});
    EXPECT_EQ(dry.status, 2) << option << ": " << dry.errors;
    EXPECT_TRUE(dry.errors.contains(message)) << option << ": " << dry.errors;
    const Ended ended =
        Render("run", scene, {"--devices=cpu0", option})->Wait();
    EXPECT_EQ(ended.status, 2) << option << ": " << ended.errors;
    EXPECT_TRUE(ended.errors.contains(message))
        << option << ": " << ended.errors;
  }
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// A dry run with a crop says it, and names the crop's own run directory.
TEST_F(EndToEndTest, ADryRunSaysTheCropAndItsRunDirectory) {
  const auto scene = WriteScene(StageOf(2, 24, 16, 8));
  const auto [ended, output] = DryRun(scene, {"--crop=8x4-2+3"});
  EXPECT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(output.contains(
      std::format("\"run_directory\":\"{}\",\"crop\":\"8x4-2+3\"",
                  RunOf("run", "1-2.crop-8x4-2+3").string())))
      << output;
}

// A render ends with a line that names the command to show its report: `umbra
// stats` with its scene and its root. That command shows the totals of the run,
// and how the frames' times spread. With --frame and --node, it shows what one
// render node did in one frame. With --node alone, it is refused, since the run
// has several frames.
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

// A stage without a range of frames renders at USD's default time, as one frame
// that is called `default`. `umbra stats` shows it by that name. Beside the
// runs of numbered frames, it counts as one more frame.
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

// A run that holds a checkpoint has frames left to render. `umbra stats` joins
// it with the frames that it has. The totals name it, with how many of its
// frames have a stats file.
TEST_F(EndToEndTest, StatsCountsARunNotCompleted) {
  const auto scene = WriteScene(StageOf(4, 24, 16, 8));
  for (const std::string_view frames : {"--frames=1..2", "--frames=3..4"}) {
    const Ended render =
        Render("run", scene, {"--devices=cpu0", std::string(frames)})->Wait();
    ASSERT_EQ(render.status, 0) << render.errors;
  }
  // The run of 3 to 4 stands for one that was suspended after frame 3.
  std::ofstream(RunOf("run", "3-4") / "checkpoint.0004") << "bytes";
  std::filesystem::remove(RunOf("run", "3-4") / "stats.0004.json");

  const auto [ended, totals] = StatsOf("run", scene);
  ASSERT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(totals.contains("Frames 1 to 3: 3 frames in ")) << totals;
  EXPECT_TRUE(totals.contains("\n  runs not completed: 3-4 (1 of 2 frames)\n"))
      << totals;
}

// `umbra stats` takes a scene. A scene that has no run is a usage error, which
// names the command that renders it. The other cases are a run directory and a
// stats file. Neither is a scene, so umbra fails to read it.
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

// `umbra stats` compares the runs of a scene with another set of runs, the
// base. It writes the comparison as text or as JSON. The cases are three bases:
// the same scene and settings under another root, other settings of the scene,
// and another scene. What the option of the base does not say is as in the runs
// themselves.
//
// umbra refuses a base that is the runs themselves. It also refuses --node,
// since a comparison matches the devices of all the render nodes by name.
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

// `umbra encode` makes a movie only from frames that are each there once. The
// cases are a frame that two runs both hold, and a frame that is missing
// between two runs. The error names the frame and the run directories, and no
// movie is written.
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
  EXPECT_FALSE(
      std::filesystem::exists(SettingsOf("twice") / "scene-beauty.mp4"));
  EXPECT_FALSE(
      std::filesystem::exists(SettingsOf("hole") / "scene-beauty.mp4"));
}

// A run that was killed early leaves the frames it finished, and no checkpoint.
// Its directory's name, 1-24, still gives every frame. `umbra encode` refuses a
// run that lacks the last four. The error names the directory and the first
// frame missing. `umbra stats` counts the frames there are.
TEST_F(EndToEndTest, ARunWithoutItsLastFramesHasNotCompleted) {
  const auto scene = WriteScene(StageOf(24, 24, 16, 1));
  const Ended rendered = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(rendered.status, 0) << rendered.errors;
  for (const int frame : {21, 22, 23, 24}) {
    std::filesystem::remove(FrameOf("run", "1-24", frame));
    std::filesystem::remove(RunOf("run", "1-24") /
                            std::format("stats.{:04}.json", frame));
  }

  const Ended refused = Encode("run", scene)->Wait();
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains(
      std::format("the run in '{}' lacks frame 21 of /Render/beauty, "
                  "'beauty.0021.exr'. The run may have been killed",
                  RunOf("run", "1-24").string())))
      << refused.errors;
  EXPECT_FALSE(std::filesystem::exists(SettingsOf("run") / "scene-beauty.mp4"));

  const auto [ended, totals] = StatsOf("run", scene);
  ASSERT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(
      totals.contains("\n  runs not completed: 1-24 (20 of 24 frames)\n"))
      << totals;

  // With a checkpoint, the run goes on from it. So the error says to render
  // again, and not to remove the directory.
  const std::filesystem::path checkpoint =
      RunOf("run", "1-24") / "checkpoint.0021";
  std::ofstream(checkpoint) << "a checkpoint";
  const Ended unfinished = Encode("run", scene)->Wait();
  EXPECT_EQ(unfinished.status, 2) << unfinished.errors;
  EXPECT_TRUE(unfinished.errors.contains(
      "lacks frame 21 of /Render/beauty, 'beauty.0021.exr'. The run has a "
      "checkpoint: running its render command again goes on with it"))
      << unfinished.errors;
  EXPECT_FALSE(unfinished.errors.contains("remove")) << unfinished.errors;
  std::filesystem::remove(checkpoint);

  // Without any frame left, the error still names the first and its directory.
  for (int frame = 1; frame <= 20; ++frame) {
    std::filesystem::remove(FrameOf("run", "1-24", frame));
  }
  const Ended none = Encode("run", scene)->Wait();
  EXPECT_EQ(none.status, 2) << none.errors;
  EXPECT_TRUE(none.errors.contains(
      std::format("from frame 1 in '{}' on", RunOf("run", "1-24").string())))
      << none.errors;
}

// `umbra encode` takes a run whose step is not 1. With a step of 2, the last
// time code of 1-24x2 is no frame of the run, whose last frame is 23. With a
// step of a half, the names of the files keep the fraction. The run of the
// images that umbra names after the scene has a step of a half too.
TEST_F(EndToEndTest, EncodeTakesACompletedRunOfAnyStep) {
  std::string stage = StageOf(24, 24, 16, 1);
  const auto scene = WriteScene(stage);
  const Ended whole =
      Render("whole", scene, {"--devices=cpu0", "--step=2"})->Wait();
  ASSERT_EQ(whole.status, 0) << whole.errors;
  const Ended whole_movie = Encode("whole", scene)->Wait();
  EXPECT_EQ(whole_movie.status, 0) << whole_movie.errors;
  EXPECT_TRUE(std::filesystem::exists(FrameOf("whole", "1-24x2", 23)));
  EXPECT_TRUE(whole_movie.errors.contains("12 frames")) << whole_movie.errors;

  const std::vector<std::string> halves = {"--devices=cpu0", "--frames=1..2",
                                           "--step=0.5"};
  stage.replace(stage.find("$F4"), 3, "$FF");
  WriteScene(stage);
  const Ended half = Render("half", scene, halves)->Wait();
  ASSERT_EQ(half.status, 0) << half.errors;
  const Ended half_movie = Encode("half", scene)->Wait();
  EXPECT_EQ(half_movie.status, 0) << half_movie.errors;
  EXPECT_TRUE(half_movie.errors.contains("3 frames")) << half_movie.errors;

  const std::string_view products = "        rel products = </Render/beauty>\n";
  stage.erase(stage.find(products), products.size());
  WriteScene(stage);
  const Ended named = Render("named", scene, halves)->Wait();
  ASSERT_EQ(named.status, 0) << named.errors;
  const Ended named_movie = Encode("named", scene)->Wait();
  EXPECT_EQ(named_movie.status, 0) << named_movie.errors;
  EXPECT_TRUE(named_movie.errors.contains("3 frames")) << named_movie.errors;
}

// `umbra encode` replaces no movie without --overwrite. Here one product's
// movie is already beside the run directories. The error names that movie and
// says to give --overwrite, and no product's movie is written. With
// --overwrite, `umbra encode` writes them all, the one that was there too.
TEST_F(EndToEndTest, EncodeReplacesAMovieThatExistsOnlyWithOverwrite) {
  const auto scene = WriteScene(TwoProducts(StageOf(2, 24, 16, 8)));
  const Ended rendered = Render("movie", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(rendered.status, 0) << rendered.errors;
  const std::filesystem::path beauty = SettingsOf("movie") / "scene-beauty.mp4";
  const std::filesystem::path plate = SettingsOf("movie") / "scene-plate.mp4";
  std::ofstream(beauty) << "an earlier movie\n";

  const Ended refused = Encode("movie", scene)->Wait();
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains(
      std::format("encode: '{}' exists already; give --overwrite to replace it",
                  beauty.string())))
      << refused.errors;
  EXPECT_EQ(Contents(beauty), "an earlier movie\n");
  EXPECT_FALSE(std::filesystem::exists(plate));

  const Ended encoded = Encode("movie", scene, {"--overwrite"})->Wait();
  ASSERT_EQ(encoded.status, 0) << encoded.errors;
  EXPECT_NE(Contents(beauty), "an earlier movie\n");
  EXPECT_GT(std::filesystem::file_size(beauty), 0U);
  EXPECT_GT(std::filesystem::file_size(plate), 0U);
  EXPECT_FALSE(std::filesystem::exists(beauty.string() + ".tmp"));
}

// `umbra encode --dry-run` checks the movies without a frame: here nothing is
// rendered yet. It prints the movies as one line of JSON, and creates nothing.
// Once a movie is there, the dry run refuses it with the message of the
// command, and accepts it with --overwrite. The movie stays as it is.
TEST_F(EndToEndTest, AnEncodeDryRunChecksTheMoviesWithoutAFrame) {
  const auto scene = WriteScene(TwoProducts(StageOf(2, 24, 16, 8)));
  const std::filesystem::path beauty = SettingsOf("run") / "scene-beauty.mp4";
  const std::filesystem::path plate = SettingsOf("run") / "scene-plate.mp4";

  const auto [ended, output] = EncodeDryRun("run", scene);
  EXPECT_EQ(ended.status, 0) << ended.errors;
  const base::core::Build build = base::core::ThisBuild();
  EXPECT_EQ(output,
            std::format("{{\"version\":\"{}\",\"commit\":\"{}\","
                        "\"scene\":\"scene\",\"settings\":\"final\","
                        "\"directory\":\"{}\",\"movies\":[\"{}\","
                        "\"{}\"]}}\n",
                        build.version, build.commit, SettingsOf("run").string(),
                        beauty.string(), plate.string()));
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));

  std::filesystem::create_directories(SettingsOf("run"));
  std::ofstream(beauty) << "an earlier movie\n";
  const auto [refused, refused_output] = EncodeDryRun("run", scene);
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains(
      std::format("encode: '{}' exists already; give --overwrite to replace it",
                  beauty.string())))
      << refused.errors;
  EXPECT_EQ(refused_output, "");
  const auto [replaced, replaced_output] =
      EncodeDryRun("run", scene, {"--overwrite"});
  EXPECT_EQ(replaced.status, 0) << replaced.errors;
  EXPECT_EQ(replaced_output, output);
  EXPECT_EQ(Contents(beauty), "an earlier movie\n");
  EXPECT_FALSE(std::filesystem::exists(plate));
}

// SIGTERM stops an encode. The case has two products, encoded in their order:
// beauty, then plate. Once plate's temporary file is there, SIGTERM stops the
// encode, and a SIGINT after it changes nothing but a line. The encode exits
// with 75, and says so. The first movie stays, and the second one and its
// temporary file are not there. stats.encode.json holds the first movie
// alone.
//
// The test has to see plate's temporary file before the encode ends, so the
// movies need enough frames and pixels that plate's encode lasts many times
// kPoll, the poll of AwaitFile. The render of those frames costs far more than
// their encode, so the stage is as small as that allows: the render then ends
// well within kPatience under the sanitizers.
TEST_F(EndToEndTest, SigtermStopsAnEncodeAndKeepsTheMoviesThatAreComplete) {
  const auto scene = WriteScene(TwoProducts(StageOf(16, 160, 90, 1)));
  const Ended rendered = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(rendered.status, 0) << rendered.errors;
  const std::filesystem::path beauty = SettingsOf("run") / "scene-beauty.mp4";
  const std::filesystem::path plate = SettingsOf("run") / "scene-plate.mp4";

  auto encode = Encode("run", scene);
  ASSERT_TRUE(AwaitFile(plate.string() + ".tmp"));
  encode->Signal(SIGTERM);
  encode->Signal(SIGINT);
  const Ended stopped = encode->Wait();

  EXPECT_EQ(stopped.status, 75) << stopped.errors;
  EXPECT_TRUE(stopped.errors.contains(std::format(
      "encode: stopped before '{}' was complete; 1 of 2 movies are written",
      plate.string())))
      << stopped.errors;
  EXPECT_TRUE(stopped.errors.contains("already stopping; Ctrl-\\ ends at once"))
      << stopped.errors;
  EXPECT_GT(std::filesystem::file_size(beauty), 0U);
  EXPECT_FALSE(std::filesystem::exists(plate));
  EXPECT_FALSE(std::filesystem::exists(plate.string() + ".tmp"));
  const std::string figures = Contents(SettingsOf("run") / "stats.encode.json");
  EXPECT_TRUE(figures.contains("\"scene-beauty.mp4\"")) << figures;
  EXPECT_FALSE(figures.contains("scene-plate.mp4")) << figures;
}

// Whether the file of a frame at `file` has the layer umbraDenoise.
bool IsDenoised(const std::filesystem::path& file) {
  const auto header = base::bridge::oiio::ReadExrHeader(file.string());
  EXPECT_TRUE(header.has_value())
      << file << ": " << (header ? "" : header.error().message());
  return header.has_value() &&
         std::ranges::contains(header->layers, "umbraDenoise",
                               &base::bridge::oiio::ExrHeaderLayer::name);
}

// Waits at most kPatience until the file of a frame at `file` has the layer
// umbraDenoise. The file is replaced by a rename, so each read sees a whole
// file. Returns whether it has the layer.
bool AwaitDenoised(const std::filesystem::path& file) {
  const auto deadline = std::chrono::steady_clock::now() + kPatience;
  while (!IsDenoised(file)) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    std::this_thread::sleep_for(kPoll);
  }
  return true;
}

// `umbra denoise --dry-run` checks the products without a frame: here nothing
// is rendered yet. A product without the albedo and the normal vars is refused
// with the message of the command, and prints nothing. A product with them
// passes, and the line holds the build, the scene, the settings and their
// directory. Neither creates anything.
TEST_F(EndToEndTest, ADenoiseDryRunChecksTheProductsWithoutAFrame) {
  const auto lacking = WriteScene(StageOf(2, 24, 16, 8));
  const auto [refused, refused_output] = DryRunOf("denoise", "run", lacking);
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains(
      "/Render/beauty has no var of the albedo and normal: render it with the "
      "missing vars, or leave it out with --exclude-product='beauty.$F4.exr'"))
      << refused.errors;
  EXPECT_EQ(refused_output, "");

  const auto scene = WriteScene(Denoisable(StageOf(2, 24, 16, 8)));
  const auto [ended, output] = DryRunOf("denoise", "run", scene);
  EXPECT_EQ(ended.status, 0) << ended.errors;
  const base::core::Build build = base::core::ThisBuild();
  EXPECT_EQ(output, std::format("{{\"version\":\"{}\",\"commit\":\"{}\","
                                "\"scene\":\"scene\",\"settings\":\"final\","
                                "\"directory\":\"{}\"}}\n",
                                build.version, build.commit,
                                SettingsOf("run").string()));
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// SIGTERM stops a denoise. The case has 24 frames, denoised in their order, so
// that the frames after the first take longer than the signal takes to stop
// the denoise. Once the first frame has its layer, SIGTERM stops the denoise,
// and a SIGINT after it changes nothing but a line. The denoise finishes the
// frame in progress, exits with 75, and says how many frames it left. Every
// frame's file reads whole. The same command then denoises the frames left,
// skips those denoised, and exits with 0.
TEST_F(EndToEndTest, SigtermStopsADenoiseAndTheSameCommandGoesOn) {
  const auto scene = WriteScene(Denoisable(StageOf(24, 160, 90, 1)));
  const Ended rendered = Render("run", scene, {"--devices=cpu0"})->Wait();
  ASSERT_EQ(rendered.status, 0) << rendered.errors;
  const std::filesystem::path first = FrameOf("run", "1-24", 1);
  const std::filesystem::path last = FrameOf("run", "1-24", 24);

  auto denoise = Denoise("run", scene);
  ASSERT_TRUE(AwaitDenoised(first));
  denoise->Signal(SIGTERM);
  denoise->Signal(SIGINT);
  const Ended stopped = denoise->Wait();

  EXPECT_EQ(stopped.status, 75) << stopped.errors;
  EXPECT_TRUE(stopped.errors.contains("denoise: stopped, with "))
      << stopped.errors;
  EXPECT_TRUE(stopped.errors.contains("already stopping; Ctrl-\\ ends at once"))
      << stopped.errors;
  EXPECT_TRUE(IsDenoised(first));
  EXPECT_FALSE(IsDenoised(last));
  for (int frame = 1; frame <= 24; ++frame) {
    EXPECT_FALSE(std::filesystem::exists(
        FrameOf("run", "1-24", frame).string() + ".tmp"));
  }

  const Ended resumed = Denoise("run", scene)->Wait();
  EXPECT_EQ(resumed.status, 0) << resumed.errors;
  for (int frame = 1; frame <= 24; ++frame) {
    EXPECT_TRUE(IsDenoised(FrameOf("run", "1-24", frame))) << frame;
  }
}

// --devices=none,<kind> without --cluster is a usage error. With it, umbra
// starts no render node, so somebody has to join. Render nodes join a cluster.
TEST_F(EndToEndTest, DevicesNoneWithoutAClusterIsAUsageError) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {"--devices=none,cpu"})->Wait();
  EXPECT_EQ(ended.status, 2);
  EXPECT_TRUE(ended.errors.contains(
      "--devices=none,cpu needs --cluster: without devices of its own, the "
      "coordinator node renders only with render nodes that join it"))
      << ended.errors;
}

// --dry-run checks a render without rendering it, and prints what it would
// render as one line of JSON. The line holds umbra's version and commit, which
// penumbra, the farm manager, compares with its own. It holds the scene, the
// settings, their directory and the frames. A dry run creates nothing, not even
// the root.
//
// In the case, --frames and --step pick the frames. The device cpu99 is on no
// machine. The dry run passes all the same, since the render may run on another
// machine.
TEST_F(EndToEndTest, ADryRunPrintsWhatItWouldRenderAndWritesNothing) {
  const auto scene = WriteScene(StageOf(6, 24, 16, 8));
  const auto [ended, output] =
      DryRun(scene, {"--frames=2..6", "--step=2", "--devices=cpu99"});
  EXPECT_EQ(ended.status, 0) << ended.errors;
  const base::core::Build build = base::core::ThisBuild();
  EXPECT_EQ(output,
            std::format("{{\"version\":\"{}\",\"commit\":\"{}\","
                        "\"scene\":\"scene\",\"settings\":\"final\","
                        "\"directory\":\"{}\",\"run_directory\":\"{}\","
                        "\"crop\":null,\"frames\":[2.0,4.0,6.0],"
                        "\"checkpoints\":{{}}}}\n",
                        build.version, build.commit, SettingsOf("run").string(),
                        RunOf("run", "2-6x2").string()));
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// Every value of --devices that says no kind of device, or both kinds, is a
// usage error, with and without --dry-run. So is a kind on its own, a name
// beside a kind, and a name of no device. Each message says what to write
// instead. Nothing renders: the run directory is never made.
TEST_F(EndToEndTest, DevicesOfNoKindOrOfBothAreUsageErrors) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"none", "write --devices=none,cpu or --devices=none,gpu"},
      {"all", "write --devices=all,cpu or --devices=all,gpu"},
      {"gpu", "write --devices=all,gpu for every one"},
      {"cpu", "write --devices=all,cpu for every one"},
      {"cpu0,gpu0", "write --devices=cpu0 or --devices=gpu0"},
      {"gpu0,cpu1,cpu0", "write --devices=cpu1,cpu0 or --devices=gpu0"},
      {"all,gpu0", "write all or none with one kind"},
      {"none,cpu0", "write all or none with one kind"},
      {"cpu0,gpu", "write all or none with one kind"},
      {"all,cpu,gpu", "write all or none with one kind"},
      {"cpu0,", "a device name is empty"},
      {"cpu0,cpu0", "device 'cpu0' is given twice"},
      {"tpu0", "unknown device 'tpu0'"},
  };
  for (const auto& [value, message] : cases) {
    const std::string option = std::format("--devices={}", value);
    const Ended refused = Render("run", scene, {option})->Wait();
    EXPECT_EQ(refused.status, 2) << value << ": " << refused.errors;
    EXPECT_TRUE(refused.errors.contains(message)) << refused.errors;
    const auto [dry, output] = DryRun(scene, {option});
    EXPECT_EQ(dry.status, 2) << value << ": " << dry.errors;
    EXPECT_TRUE(dry.errors.contains(message)) << dry.errors;
    EXPECT_TRUE(output.empty()) << output;
  }
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

// `umbra join` refuses the same values as `umbra render`. It refuses none too,
// with a kind or without, since a render node renders on devices of its own.
TEST_F(EndToEndTest, ARenderNodeRefusesDevicesOfNoKindAndNone) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"all", "write --devices=all,cpu or --devices=all,gpu"},
      {"cpu0,gpu0", "write --devices=cpu0 or --devices=gpu0"},
      {"none", "leaves the render node nothing to render on"},
      {"none,cpu", "leaves the render node nothing to render on"},
      {"none,gpu", "leaves the render node nothing to render on"},
  };
  for (const auto& [value, message] : cases) {
    const Ended refused =
        Join("node", {"--cluster=e2e", std::format("--devices={}", value)})
            ->Wait();
    EXPECT_EQ(refused.status, 2) << value << ": " << refused.errors;
    EXPECT_TRUE(refused.errors.contains(message)) << refused.errors;
  }
}

// A dry run does not look at the machine. So it accepts every GPU where there
// may be none, since the render may run on another machine.
TEST_F(EndToEndTest, ADryRunAcceptsGpusOnAnyMachine) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  for (const std::string_view value : {"all,gpu", "gpu0,gpu3", "all,cpu"}) {
    const auto [ended, output] =
        DryRun(scene, {std::format("--devices={}", value)});
    EXPECT_EQ(ended.status, 0) << value << ": " << ended.errors;
  }
}

// A dry run lists the checkpoints in the run directories of its settings, each
// with its kind of device. A suspended run on CPUs leaves the first. The second
// is damaged: its kind is null, and the dry run still passes. A run directory
// without a checkpoint is not listed.
TEST_F(EndToEndTest, ADryRunGivesTheKindOfEachCheckpoint) {
  const auto scene = WriteScene(StageOf(12, 24, 16, 64));
  auto run = Render("run", scene, {"--devices=cpu0"});
  ASSERT_TRUE(AwaitFile(FrameOf("run", "1-12", 1)));
  run->Signal(SIGTERM);
  const Ended suspended = run->Wait();
  ASSERT_EQ(suspended.status, 75) << suspended.errors;
  std::filesystem::create_directories(RunOf("run", "13-13"));
  std::ofstream(RunOf("run", "13-13") / "checkpoint.0013")
      << "not a checkpoint";
  std::filesystem::create_directories(RunOf("run", "14-14"));

  const auto [ended, output] = DryRun(scene, {"--devices=all,gpu"});

  EXPECT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(
      output.contains("\"checkpoints\":{\"1-12\":\"cpu\",\"13-13\":null}"))
      << output;
}

// Without --devices, umbra renders on the CPUs alone, also on a machine with a
// GPU. The stats file of the frame names no GPU among the devices. When the
// machine has a usable GPU, the run ends with the idle-gpu hint, which names
// --devices=all,gpu. Without one, there is no hint.
TEST_F(EndToEndTest, ARunRendersOnTheCpusByDefaultAndSaysThatAGpuWasIdle) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {})->Wait();
  ASSERT_EQ(ended.status, 0) << ended.errors;
  const std::string stats = Contents(RunOf("run", "1-1") / "stats.0001.json");
  EXPECT_TRUE(stats.contains("\"kind\":\"cpu\"")) << stats;
  EXPECT_FALSE(stats.contains("\"kind\":\"gpu\"")) << stats;
  const bool gpu = HasGpu();
  EXPECT_EQ(stats.contains("\"idle-gpu\""), gpu) << stats;
  EXPECT_EQ(ended.errors.contains("--devices=all,gpu"), gpu) << ended.errors;
}

// --devices=all,gpu renders on the GPUs and on no CPU device, with no idle-gpu
// hint. On a machine without a usable GPU, it is an error that says so, and
// umbra does not render on the CPUs instead.
TEST_F(EndToEndTest, EveryGpuRendersAloneOrIsAnErrorWithoutOne) {
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  const Ended ended = Render("run", scene, {"--devices=all,gpu"})->Wait();
  if (!HasGpu()) {
    EXPECT_EQ(ended.status, 2) << ended.errors;
    EXPECT_TRUE(ended.errors.contains("--devices=all,gpu: no usable GPU"))
        << ended.errors;
    EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
    return;
  }
  ASSERT_EQ(ended.status, 0) << ended.errors;
  const std::string stats = Contents(RunOf("run", "1-1") / "stats.0001.json");
  EXPECT_TRUE(stats.contains("\"kind\":\"gpu\"")) << stats;
  EXPECT_FALSE(stats.contains("\"kind\":\"cpu\"")) << stats;
  EXPECT_FALSE(stats.contains("\"idle-gpu\"")) << stats;
}

// A run on CPUs that was suspended is refused on the GPUs. The message names
// both kinds, and the option to resume with. The checkpoint stays, and the run
// goes on with that option.
TEST_F(EndToEndTest, ARunOnCpusDoesNotResumeOnGpus) {
  if (!HasGpu()) {
    GTEST_SKIP() << "no usable GPU";
  }
  const auto scene = WriteScene(StageOf(12, 24, 16, 64));
  auto run = Render("run", scene, {"--devices=cpu0"});
  ASSERT_TRUE(AwaitFile(FrameOf("run", "1-12", 1)));
  run->Signal(SIGTERM);
  const Ended suspended = run->Wait();
  ASSERT_EQ(suspended.status, 75) << suspended.errors;

  const Ended refused = Render("run", scene, {"--devices=all,gpu"})->Wait();
  EXPECT_EQ(refused.status, 2) << refused.errors;
  EXPECT_TRUE(refused.errors.contains(
      "the kind of device changed: the checkpoint's run had CPU devices, this "
      "one has GPU devices; resume it with --devices=all,cpu"))
      << refused.errors;
  EXPECT_EQ(CheckpointsIn(RunOf("run", "1-12")).size(), 1U);

  const Ended resumed = Render("run", scene, {"--devices=all,cpu"})->Wait();
  EXPECT_EQ(resumed.status, 0) << resumed.errors;
}

// One machine offers both kinds of device to a cluster with two `umbra join`.
// Each run is served by the render node of its kind alone. The other says why
// it takes no part, opens no scene, and serves the next run of its kind. The
// case is a run on CPUs, and then a run on GPUs, with the same two render
// nodes. Neither coordinator node has devices of its own.
TEST_F(EndToEndTest, TwoRenderNodesOfOneMachineEachServeTheRunsOfTheirKind) {
  const auto interface = MulticastInterface();
  if (!interface.has_value() || !HasGpu()) {
    GTEST_SKIP() << "no interface with multicast for mDNS, or no usable GPU";
  }
  const std::string cluster = std::format("--cluster=e2e-kinds-{}", getpid());
  const std::string on = std::format("--interface={}", *interface);
  const auto scene = WriteScene(StageOf(1, 24, 16, 8));
  auto cpus = Join("cpus", {cluster, on, "--devices=cpu0"});
  auto gpus = Join("gpus", {cluster, on, "--devices=all,gpu"});
  ASSERT_TRUE(cpus->HasWritten("Looking for the coordinator node"));
  ASSERT_TRUE(gpus->HasWritten("Looking for the coordinator node"));

  const Ended first =
      Render("first", scene, {cluster, on, "--devices=none,cpu"})->Wait();
  ASSERT_EQ(first.status, 0) << first.errors;
  const std::string on_cpus =
      Contents(RunOf("first", "1-1") / "stats.0001.json");
  EXPECT_TRUE(on_cpus.contains("\"kind\":\"cpu\"")) << on_cpus;
  EXPECT_FALSE(on_cpus.contains("\"kind\":\"gpu\"")) << on_cpus;

  const Ended second =
      Render("second", scene, {cluster, on, "--devices=none,gpu"})->Wait();
  ASSERT_EQ(second.status, 0) << second.errors;
  const std::string on_gpus =
      Contents(RunOf("second", "1-1") / "stats.0001.json");
  EXPECT_TRUE(on_gpus.contains("\"kind\":\"gpu\"")) << on_gpus;
  EXPECT_FALSE(on_gpus.contains("\"kind\":\"cpu\"")) << on_gpus;
  EXPECT_FALSE(second.errors.contains("Lost render node")) << second.errors;

  for (Umbra* const node : {cpus.get(), gpus.get()}) {
    node->Signal(SIGTERM);
    const Ended stopped = node->Wait();
    EXPECT_EQ(stopped.status, 0) << stopped.errors;
    EXPECT_FALSE(stopped.errors.contains("Cannot take part")) << stopped.errors;
  }
}

// Without --frames, a dry run prints every frame of the stage's range.
TEST_F(EndToEndTest, ADryRunWithoutFramesGivesTheStagesRange) {
  const auto scene = WriteScene(StageOf(3, 24, 16, 8));
  const auto [ended, output] = DryRun(scene);
  EXPECT_EQ(ended.status, 0) << ended.errors;
  EXPECT_TRUE(output.contains("\"frames\":[1.0,2.0,3.0]")) << output;
}

// A dry run refuses what a render refuses, with the same message and exit
// status 2. In the case, the scene has no settings of the name given. The
// message lists the names that it has. The option is --render-settings, and
// --settings is unknown.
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

// A name that two RenderSettings prims share does not say which to render, so
// it is refused. The message lists the paths of both.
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

// A dry run over several frames refuses an image whose name has no place for
// the frame's number, as a render does. Each frame would write over the one
// before. Over one frame, the same image passes. The dry run writes nothing.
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

// A device that the machine lacks, such as cpu99, is a usage error. The render
// node that umbra starts could not use it, and would never join. `umbra render`
// would then wait for it for nothing. So `umbra render` checks the devices
// first.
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

// The render node that umbra starts holds the cluster token. This is a secret
// that the processes of a cluster share, and that each proves to the other that
// it knows (include/umbra/network/transport/token.h). In the case, the token
// comes from UMBRA_CLUSTER_TOKEN, which the render node inherits. It proves the
// token, and joins.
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

// A token file that others than its owner may read is a usage error, since the
// token is a secret. The error says how to fix it. A token that is too short is
// a usage error too.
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

// The command that starts a render node is `join`, and its help shows. Another
// name is an unknown command, a usage error. The case is `render-node`.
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

// `umbra check` syncs each frame of --frames and says that it fits the CPU,
// as text and as a line of JSON that parses, and exits 0. It writes no run
// directory.
TEST_F(EndToEndTest, CheckSaysThatEachFrameFitsTheCpu) {
  const auto scene = WriteScene(StageOf(2, 24, 16, 8));
  const auto checked = [&](std::vector<std::string> options) {
    std::vector<std::string> arguments{"check", "--devices=cpu0",
                                       "--frames=1..2"};
    std::ranges::move(options, std::back_inserter(arguments));
    arguments.push_back(scene.string());
    const std::filesystem::path output =
        directory_ / std::format("check-{}.out", renders_);
    Umbra umbra(std::move(arguments),
                directory_ / std::format("check-{}.log", renders_++), output);
    Ended ended = umbra.Wait();
    return std::pair{std::move(ended), Contents(output)};
  };

  const auto [text, said] = checked({});
  ASSERT_EQ(text.status, 0) << text.errors;
  EXPECT_TRUE(said.starts_with("cpu0: it fits in frame ")) << said;

  const auto [json, line] = checked({"--json"});
  ASSERT_EQ(json.status, 0) << json.errors;
  const auto parsed = base::bridge::json::Parse(line);
  ASSERT_TRUE(parsed.has_value()) << line;
  const auto* const fits = base::bridge::json::Find(*parsed, "fits");
  ASSERT_NE(fits, nullptr) << line;
  EXPECT_TRUE(std::holds_alternative<bool>(fits->data()) &&
              std::get<bool>(fits->data()))
      << line;
  EXPECT_TRUE(line.contains(R"("frames":[1.0,2.0])")) << line;
  EXPECT_FALSE(std::filesystem::exists(directory_ / "run"));
}

}  // namespace
}  // namespace umbra::end_to_end
