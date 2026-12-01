// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The integration test of a distributed render: a coordinator and workers
// run as umbra processes on one network, as they would on several machines,
// and workers fail, leave and join while the run renders
// (docs/adr/0024-workers-find-their-coordinator-by-mdns.md).
//
// A sample pass is the same computation on every device, so a product split
// among any devices, in any order, is the same image up to the rounding of
// the merge, which averages the devices' films weighted by their passes
// (include/umbra/device/device.h). That holds only if every pass reaches the
// merge exactly once: a pass lost with a worker that fails is missing from
// the average, and a pass returned and rendered again, but also merged from
// the worker that first took it, counts twice. The test checks both
// consequences: each product's merged passes, as the run's report counts
// them (apps/umbra/stats_report.h), add up to its samples per pixel, and its
// image matches that of a render on one device alone.
//
// The workers find their coordinator by mDNS, which needs an interface with
// multicast other than loopback. The test runs in a network namespace of its
// own, where `python3 -m forge check --label cluster` creates one, umbra0,
// and names it in UMBRA_TEST_INTERFACE (CONTRIBUTING.md, Testing policy); it
// needs CAP_NET_ADMIN there, so it carries the CTest label `cluster`, which
// the test presets leave out.
//
// 1. Render the scene on cpu0 alone: the reference.
// 2. Start a coordinator with no device of its own and two workers, A and
//    B, and wait until both have joined and the first product renders.
// 3. Kill A with SIGKILL, mid-product: its connections close with the
//    passes it took, which go to the others.
// 4. Start C, which joins the run in progress and catches up from a
//    snapshot of the stage.
// 5. Send B SIGTERM: it leaves cleanly, returning the passes it did not
//    render.
// 6. Once the coordinator has written every frame, compare its report and
//    its images with the reference's.

#include <fcntl.h>
#include <gtest/gtest.h>
// kill and SIGKILL are POSIX's, which <csignal> does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "umbra/core/error.h"
#include "umbra/ext/oiio/oiio.h"

namespace umbra::umbra {
namespace {

// The frames the scene renders, both included: three, so that a worker
// that joins late may land in any of them.
constexpr int kFirstFrame = 1;
constexpr int kLastFrame = 3;
// How long a step waits for what it expects: a render on a slow runner's
// few cores takes a while, but a step that never comes fails the test
// rather than hang it.
constexpr std::chrono::minutes kStepTimeout{5};
// How often a wait reads the logs and the processes again.
constexpr std::chrono::milliseconds kPollInterval{50};
// The relative difference two images may have at a pixel: twice the
// rounding of a half float, which has 10 bits of mantissa (2⁻¹⁰). The
// merge averages floats in another order than one device does, so its
// values may round to the neighbouring half.
constexpr float kRelativeTolerance = 2.0F / 1024.0F;
// The difference allowed at any pixel, however dark, in the color's units
// (radiance, W/(m²·sr)): a pixel near black rounds to a subnormal half.
constexpr float kAbsoluteTolerance = 1.0e-6F;

// The text of the file at `path`, empty when it cannot be read yet.
std::string ReadFile(const std::filesystem::path& path) {
  const std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return std::move(text).str();
}

// How many times `needle` occurs in `text`, without overlap.
std::size_t Occurrences(std::string_view text, std::string_view needle) {
  std::size_t count = 0;
  for (std::size_t found = text.find(needle); found != std::string_view::npos;
       found = text.find(needle, found + needle.size())) {
    ++count;
  }
  return count;
}

// An umbra process the test started, whose stderr goes to a file. It is
// killed and reaped when destroyed, so a test that fails leaves none
// behind.
class Process {
 public:
  // Starts umbra with `args`, its stderr into `log` and its stdout to
  // /dev/null. Fails the test, with no process, when it cannot start.
  Process(std::vector<std::string> args, std::filesystem::path log)
      : log_(std::move(log)) {
    args.insert(args.begin(), UMBRA_TEST_BINARY);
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
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, log_.c_str(),
                                     O_WRONLY | O_CREAT | O_TRUNC, 0644);
    // Its environment is the test's.
    const int spawned = posix_spawn(&pid_, argv.front(), &actions, nullptr,
                                    argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    if (spawned != 0) {
      pid_ = 0;
      ADD_FAILURE() << "cannot start " << args.front() << ": "
                    << std::generic_category().message(spawned);
    }
  }

  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;
  Process(Process&&) = delete;
  Process& operator=(Process&&) = delete;

  // Kills it with SIGKILL and reaps it, if it still runs.
  ~Process() {
    if (IsRunning()) {
      Signal(SIGKILL);
      static_cast<void>(waitpid(pid_, nullptr, 0));
    }
  }

  // Sends it `signal`, if it still runs.
  void Signal(int signal) const {
    if (pid_ != 0 && !status_.has_value()) {
      kill(pid_, signal);
    }
  }

  // Whether it has not exited yet: reaps it when it has.
  bool IsRunning() {
    if (pid_ == 0 || status_.has_value()) {
      return false;
    }
    int status = 0;
    // NOLINTNEXTLINE(misc-include-cleaner): <sys/wait.h> defines it.
    if (waitpid(pid_, &status, WNOHANG) == pid_) {
      status_ = status;
      return false;
    }
    return true;
  }

  // Its exit status once it exits within kStepTimeout, as the shell gives
  // it: 128 plus the signal that killed it, if one did. None when it still
  // runs; it is killed when destroyed.
  std::optional<int> Wait() {
    const auto deadline = std::chrono::steady_clock::now() + kStepTimeout;
    while (IsRunning()) {
      if (std::chrono::steady_clock::now() > deadline) {
        return std::nullopt;
      }
      std::this_thread::sleep_for(kPollInterval);
    }
    if (!status_.has_value()) {
      return std::nullopt;
    }
    const int status = *status_;
    // NOLINTNEXTLINE(misc-include-cleaner): <sys/wait.h> defines it.
    if (WIFSIGNALED(status)) {
      // NOLINTNEXTLINE(misc-include-cleaner): <sys/wait.h> defines it.
      return 128 + WTERMSIG(status);
    }
    // NOLINTNEXTLINE(misc-include-cleaner): <sys/wait.h> defines it.
    return WEXITSTATUS(status);
  }

  // What it has written to stderr so far.
  [[nodiscard]] std::string Log() const { return ReadFile(log_); }

  // Waits until its stderr holds `needle` at least `count` times. Fails
  // when it exits first, or after kStepTimeout, with its log.
  testing::AssertionResult AwaitLog(std::string_view needle,
                                    std::size_t count = 1) {
    const auto deadline = std::chrono::steady_clock::now() + kStepTimeout;
    while (true) {
      // Whether it runs is known before its log is read, so that a line it
      // writes just before it exits is seen before the wait gives up.
      const bool running = IsRunning();
      const std::string log = Log();
      if (Occurrences(log, needle) >= count) {
        return testing::AssertionSuccess();
      }
      if (!running || std::chrono::steady_clock::now() > deadline) {
        return testing::AssertionFailure()
               << (running ? "timed out" : "exited") << " waiting for '"
               << needle << "' ×" << count << "; its log:\n"
               << log;
      }
      std::this_thread::sleep_for(kPollInterval);
    }
  }

 private:
  // Its process id; 0 when it did not start.
  pid_t pid_ = 0;
  // Its status as waitpid gives it, once it has exited and been reaped.
  std::optional<int> status_;
  // The file its stderr goes to.
  std::filesystem::path log_;
};

// The numbers that follow each `"<name>":` of a line of the report, in
// order. The report's lines are compact JSON whose members it names
// (apps/umbra/stats_report.cc); `passes` and `samples_per_pixel` are named
// only in a product's render.
std::vector<std::uint64_t> Figures(std::string_view line,
                                   std::string_view name) {
  const std::string key = std::format("\"{}\":", name);
  std::vector<std::uint64_t> figures;
  for (std::size_t found = line.find(key); found != std::string_view::npos;
       found = line.find(key, found + key.size())) {
    const std::string_view rest = line.substr(found + key.size());
    std::uint64_t value = 0;
    const auto parsed = std::from_chars(std::to_address(rest.begin()),
                                        std::to_address(rest.end()), value);
    if (parsed.ec == std::errc()) {
      figures.push_back(value);
    }
  }
  return figures;
}

// The products of a line of the report, each from its `"file":` to the
// next product's.
std::vector<std::string_view> Products(std::string_view line) {
  constexpr std::string_view kKey = "\"file\":";
  std::vector<std::string_view> products;
  std::size_t start = line.find(kKey);
  while (start != std::string_view::npos) {
    const std::size_t next = line.find(kKey, start + kKey.size());
    products.push_back(line.substr(start, next == std::string_view::npos
                                              ? std::string_view::npos
                                              : next - start));
    start = next;
  }
  return products;
}

// The lines of the report of the run in `run_directory`.
std::vector<std::string> ReportLines(
    const std::filesystem::path& run_directory) {
  std::vector<std::string> lines;
  std::ifstream report(run_directory / "stats.jsonl");
  for (std::string line; std::getline(report, line);) {
    if (!line.empty()) {
      lines.push_back(line);
    }
  }
  return lines;
}

// Whether the color of the product file `name` of the run in `run` matches
// that of the reference's, `reference`, pixel by pixel within the rounding
// of a half float.
testing::AssertionResult SameColor(const std::filesystem::path& reference,
                                   const std::filesystem::path& run,
                                   const std::string& name) {
  const auto expected =
      ext::oiio::ReadExrRgb((reference / name).string(), "color");
  const auto actual = ext::oiio::ReadExrRgb((run / name).string(), "color");
  if (!expected.has_value() || !actual.has_value()) {
    return testing::AssertionFailure()
           << name << ": "
           << (expected.has_value() ? actual.error() : expected.error())
                  .message();
  }
  if (expected->size() != actual->size()) {
    return testing::AssertionFailure() << name << ": " << actual->size()
                                       << " values, not " << expected->size();
  }
  std::size_t differ = 0;
  float worst = 0.0F;
  for (const auto [want, got] : std::views::zip(*expected, *actual)) {
    const float allowed =
        (kRelativeTolerance * std::max(std::abs(want), std::abs(got))) +
        kAbsoluteTolerance;
    if (!(std::abs(want - got) <= allowed)) {
      ++differ;
      worst = std::max(worst, std::abs(want - got));
    }
  }
  if (differ > 0) {
    return testing::AssertionFailure()
           << name << ": " << differ << " of " << expected->size()
           << " values differ beyond rounding, by up to " << worst;
  }
  return testing::AssertionSuccess();
}

// Workers that fail, leave and join a distributed render: every pass is
// merged once, and the frames are those of one device.
TEST(ClusterTest, WorkersFailLeaveAndJoinWhileTheRunRenders) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing sets the environment.
  const char* const interface = std::getenv("UMBRA_TEST_INTERFACE");
  ASSERT_NE(interface, nullptr)
      << "UMBRA_TEST_INTERFACE is not set: run this test with "
         "`python3 -m forge check --label cluster`, which creates its "
         "network";
  const std::string scene = UMBRA_TEST_SCENE;
  const std::string frames =
      std::format("--frames={}..{}", kFirstFrame, kLastFrame);
  // A name no other test's coordinator on the same network claims.
  const std::string cluster = std::format("--cluster=umbra-test-{}", getpid());
  const std::string interface_flag = std::format("--interface={}", interface);
  const std::filesystem::path root =
      std::filesystem::path(testing::TempDir()) /
      std::format("umbra-cluster-test-{}", getpid());
  std::filesystem::remove_all(root);
  std::filesystem::create_directories(root);
  const std::string scene_stem = std::filesystem::path(scene).stem().string();

  // 1. The reference, on one device.
  {
    Process reference(
        {
            "render",
            "--devices=cpu0",
            frames,
            std::format("--root={}", (root / "reference").string()),
            "--no-checkpoint",
            scene,
        },
        root / "reference.log");
    ASSERT_EQ(reference.Wait(), 0) << reference.Log();
  }

  // 2. The coordinator, with no device of its own, and workers A and B.
  Process coordinator(
      {
          "render",
          cluster,
          interface_flag,
          "--devices=none",
          frames,
          std::format("--root={}", (root / "run").string()),
          "--stats",
          "--no-checkpoint",
          scene,
      },
      root / "coordinator.log");
  Process worker_a(
      {
          "worker",
          cluster,
          interface_flag,
          "--devices=cpu0",
      },
      root / "a.log");
  Process worker_b(
      {
          "worker",
          cluster,
          interface_flag,
          "--devices=cpu0",
      },
      root / "b.log");
  ASSERT_TRUE(coordinator.AwaitLog(" joined from ", 2));
  // The first progress line of a product: off a terminal, one comes at
  // every tenth of its passes, so both workers hold passes by then.
  ASSERT_TRUE(coordinator.AwaitLog(" spp)"));

  // 3. A fails mid-product.
  worker_a.Signal(SIGKILL);
  ASSERT_TRUE(coordinator.AwaitLog(" failed: "));

  // 4. C joins the run in progress.
  Process worker_c(
      {
          "worker",
          cluster,
          interface_flag,
          "--devices=cpu0",
      },
      root / "c.log");
  ASSERT_TRUE(coordinator.AwaitLog("while the run renders"));
  ASSERT_TRUE(coordinator.AwaitLog(" has caught up"));

  // 5. B leaves cleanly.
  worker_b.Signal(SIGTERM);
  ASSERT_TRUE(coordinator.AwaitLog(" left the run"));
  EXPECT_EQ(worker_b.Wait(), 0) << worker_b.Log();

  // 6. The run ends; C stays for the next one until told to stop.
  ASSERT_EQ(coordinator.Wait(), 0) << coordinator.Log();
  worker_c.Signal(SIGTERM);
  EXPECT_EQ(worker_c.Wait(), 0) << worker_c.Log();
  EXPECT_EQ(worker_a.Wait(), 128 + SIGKILL);
  const std::string log = coordinator.Log();
  EXPECT_EQ(log.find("fewer samples than it asks for"), std::string::npos)
      << log;

  // Every pass merged once: in each product, the passes of the devices and
  // of the workers whose films were merged add up to its samples per pixel.
  const std::filesystem::path run_directory =
      root / "run" / scene_stem / "settings";
  const std::vector<std::string> lines = ReportLines(run_directory);
  ASSERT_EQ(lines.size(), kLastFrame - kFirstFrame + 1) << log;
  for (const std::string& line : lines) {
    const std::vector<std::string_view> products = Products(line);
    ASSERT_FALSE(products.empty()) << line;
    for (const std::string_view product : products) {
      const std::vector<std::uint64_t> spp =
          Figures(product, "samples_per_pixel");
      const std::vector<std::uint64_t> passes = Figures(product, "passes");
      ASSERT_EQ(spp.size(), 1U) << product;
      std::uint64_t merged = 0;
      for (const std::uint64_t count : passes) {
        merged += count;
      }
      EXPECT_EQ(merged, spp.front()) << product;
    }
  }

  // The same images as one device's, up to rounding.
  const std::filesystem::path reference_directory =
      root / "reference" / scene_stem / "settings";
  for (int frame = kFirstFrame; frame <= kLastFrame; ++frame) {
    EXPECT_TRUE(SameColor(reference_directory, run_directory,
                          std::format("cluster.{:04}.exr", frame)));
  }
  std::filesystem::remove_all(root);
}

}  // namespace
}  // namespace umbra::umbra
