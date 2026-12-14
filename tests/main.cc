// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Entry point of every test executable (see umbra_add_test): runs the
// GoogleTest cases linked into it on a main thread whose floating-point
// state is the one umbra renders with, so that a test sees the results a
// render computes. Subnormal flushing: see
// include/umbra/core/floating_point.h.
//
// A test that hangs fails with the stacks of its threads. CTest gives each
// test a time limit (the timeout of its test preset, or the TIMEOUT that
// umbra_add_test sets), and when a test runs past it, CTest sends the test
// process kTimeoutSignal, waits a grace period, then kills it. The signal
// is blocked on every thread but one, which waits for it and then has lldb
// attach to the process and print the backtrace of every thread before the
// process exits. So a deadlock shows where each thread is stuck, including
// the hangs ThreadSanitizer cannot see: a condition variable waiting for a
// notify that never comes, a join of a thread that waits for the joiner.
//
// A test executable that defines property tests (umbra_add_test's FUZZTEST)
// compiles this file with UMBRA_TEST_FUZZTEST, and main() then registers
// each FUZZ_TEST with GoogleTest, which runs it as one of its tests. A
// property test states what holds for every input of a domain and checks
// it on inputs FuzzTest generates; run as a test, in its unit-test mode, it
// checks the inputs of about a second, drawn from the seed the environment
// gives (FUZZTEST_PRNG_SEED, which CTest sets), and a failure prints the
// input that broke the property with that seed.

#include <gtest/gtest.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "umbra/core/thread_setup.h"

#ifdef UMBRA_TEST_FUZZTEST
#include <fuzztest/init_fuzztest.h>
#endif

namespace {

// The signal CTest sends a test that passes its timeout, which
// umbra_add_test defines (cmake/UmbraModules.cmake).
constexpr int kTimeoutSignal = UMBRA_TEST_TIMEOUT_SIGNAL;

// Has lldb attach to this process and print the backtrace of every thread
// to stderr, which CTest shows with the test's output, then waits for it.
void PrintStacks() {
  // A process may be traced only by its ancestors under the Yama security
  // module (kernel.yama.ptrace_scope = 1, Ubuntu's default), and lldb is a
  // child of this one: this lets any process of the user attach to it.
  prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY);
  std::vector<std::string> args = {
      "lldb",
      "--batch",
      "--no-lldbinit",
      // Without it lldb prints the instructions where the thread stopped
      // before the backtraces.
      "--one-line-before-file",
      "settings set stop-disassembly-display never",
      "--attach-pid",
      std::to_string(getpid()),
      "--one-line",
      "thread backtrace all",
  };
  std::vector<char*> argv;
  argv.reserve(args.size() + 1);
  for (std::string& arg : args) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);
  pid_t pid = 0;
  const int spawned =
      posix_spawnp(&pid, argv.front(), nullptr, nullptr, argv.data(), environ);
  if (spawned != 0) {
    std::fprintf(stderr, "cannot start lldb to print the stacks: %s\n",
                 std::generic_category().message(spawned).c_str());
    return;
  }
  int status = 0;
  waitpid(pid, &status, 0);
}

// Blocks kTimeoutSignal on the calling thread, and so on every thread it
// starts from then on, and starts a thread that waits for it, prints the
// stacks and ends the process. Called first thing in main, before any thread
// exists, so that no other thread can take the signal. A process that a
// test starts inherits the blocked signal too, lldb and umbra included,
// which neither uses.
void PrintStacksOnTimeout() {
  sigset_t signals{};
  sigemptyset(&signals);
  sigaddset(&signals, kTimeoutSignal);
  if (const int blocked = pthread_sigmask(SIG_BLOCK, &signals, nullptr);
      blocked != 0) {
    std::fprintf(stderr, "cannot block the timeout signal: %s\n",
                 std::generic_category().message(blocked).c_str());
    return;
  }
  // Detached: it waits for as long as the process runs, and a normal exit
  // ends it.
  std::thread([signals] {
    // Every thread first, though this one computes nothing in floating
    // point and has no crash report to run.
    umbra::core::ConfigureThread();
    int signal = 0;
    if (sigwait(&signals, &signal) != 0) {
      return;
    }
    std::fprintf(stderr,
                 "\nThe test passed its timeout: the stacks of its threads\n");
    PrintStacks();
    // Its own failure status, not the signal's default action: CTest
    // already counts the test as timed out.
    std::_Exit(EXIT_FAILURE);
  }).detach();
}

}  // namespace

int main(int argc, char** argv) {
  PrintStacksOnTimeout();
  // Before any test runs: a value that underflows must flush to zero here as
  // it does in a render, or a test could pass on results a render never gets.
  umbra::core::ConfigureThread();
  testing::InitGoogleTest(&argc, argv);
#ifdef UMBRA_TEST_FUZZTEST
  fuzztest::InitFuzzTest(&argc, &argv);
#endif
  return RUN_ALL_TESTS();
}
