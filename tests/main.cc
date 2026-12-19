// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The entry point of every test executable (see umbra_add_test). It runs
// the GoogleTest cases linked into the executable on a main thread. That
// thread has the floating-point state umbra renders with, so a test sees the
// results a render computes. include/umbra/base/thread/floating_point.h
// explains the subnormal flushing.
//
// A test that hangs fails with the stacks of its threads:
//
// 1. CTest gives each test a time limit: the timeout of its test preset, or
//    the TIMEOUT that umbra_add_test sets.
// 2. When a test runs past its limit, CTest sends the test process
//    kTimeoutSignal. CTest then waits a grace period, and kills the process.
// 3. Every thread but one blocks the signal. That one thread waits for it.
// 4. On the signal, that thread has lldb attach to the process. lldb prints
//    the backtrace of every thread, then the process exits.
//
// So a deadlock shows where each thread is stuck. That includes the hangs
// ThreadSanitizer cannot see. One is a condition variable that waits for a
// notify that never comes. Another is a join of a thread that waits for the
// joiner.
//
// A property test states what holds for every input of a domain. It checks
// that on inputs FuzzTest generates. A test executable that defines property
// tests (umbra_add_test's FUZZTEST) compiles this file with
// UMBRA_TEST_FUZZTEST. main() then registers each FUZZ_TEST with GoogleTest,
// which runs it as one of its tests.
//
// A property test run this way is in FuzzTest's unit-test mode. It checks
// inputs for about a second. They come from the seed the environment gives,
// FUZZTEST_PRNG_SEED, which CTest sets. A failure prints the input that
// breaks the property with that seed.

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

#include "umbra/base/thread/thread_setup.h"

#ifdef UMBRA_TEST_FUZZTEST
#include <fuzztest/init_fuzztest.h>
#endif

namespace {

// The signal CTest sends a test that runs past its timeout. umbra_add_test
// defines it (cmake/UmbraModules.cmake).
constexpr int kTimeoutSignal = UMBRA_TEST_TIMEOUT_SIGNAL;

// Has lldb attach to this process and print the backtrace of every thread
// to stderr, then waits for lldb to end. CTest shows stderr with the test's
// output.
void PrintStacks() {
  // Under the Yama security module, only a process's ancestors may trace it
  // (kernel.yama.ptrace_scope = 1, Ubuntu's default). lldb is a child of this
  // process. So this call lets any process of the user attach.
  prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY);
  std::vector<std::string> args = {
      "lldb",
      "--batch",
      "--no-lldbinit",
      // Without this setting, lldb prints the instructions where the thread
      // stops, before the backtraces.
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
// starts after. Then it starts a thread that waits for the signal, prints the
// stacks and ends the process. main calls it first, before any other thread
// exists, so that no other thread can take the signal. A process that a test
// starts inherits the blocked signal too, lldb and umbra included. Neither
// uses the signal.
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
  // The thread is detached. It waits for as long as the process runs, and
  // a normal exit ends it.
  std::thread([signals] {
    // Every thread configures itself first. This one does too, though it
    // computes nothing in floating point and runs no crash report.
    umbra::base::thread::ConfigureThread();
    int signal = 0;
    if (sigwait(&signals, &signal) != 0) {
      return;
    }
    std::fprintf(stderr,
                 "\nThe test passed its timeout: the stacks of its threads\n");
    PrintStacks();
    // The thread exits with a failure status of its own, not the signal's
    // default action. CTest already counts the test as timed out.
    std::_Exit(EXIT_FAILURE);
  }).detach();
}

}  // namespace

int main(int argc, char** argv) {
  PrintStacksOnTimeout();
  // The thread is configured before any test runs. A value that underflows
  // must flush to zero here as it does in a render. Otherwise a test could
  // pass on results a render never gets.
  umbra::base::thread::ConfigureThread();
  testing::InitGoogleTest(&argc, argv);
#ifdef UMBRA_TEST_FUZZTEST
  fuzztest::InitFuzzTest(&argc, &argv);
#endif
  return RUN_ALL_TESTS();
}
