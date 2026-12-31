// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The entry point of every test executable (umbra_add_test in
// cmake/UmbraModules.cmake). It runs the GoogleTest cases that are linked into
// the executable. Around them it does three things: it sets up the main thread
// as a render sets up its threads, it shows where a test that hangs is stuck,
// and it registers the property tests.
//
// The main thread. umbra renders with a mode of the CPU in which a number very
// close to zero becomes zero. include/umbra/base/thread/floating_point.h
// explains it. The tests run in the same mode, so a test sees the results that
// a render computes.
//
// A test that hangs. Two threads may each wait for the other, and then the test
// never ends. Killing it after a while says only that it was slow. To mend it,
// one needs to know what each thread was waiting for. That is in the thread's
// stack: the functions it is in, from the outermost to the one that waits. So a
// test that takes too long prints the stacks of all its threads before it ends:
//
// 1. CTest, the program that runs the tests, gives each one a time limit: the
//    timeout of its test preset, or the TIMEOUT that umbra_add_test sets.
// 2. When a test runs past its limit, CTest sends its process a signal,
//    kTimeoutSignal. A signal is a short message from the operating system to a
//    process. CTest then waits a while, and kills the process.
// 3. Every thread but one blocks the signal, so it does not reach them. That
//    one thread does nothing but wait for it.
// 4. On the signal, that thread starts lldb, the debugger. lldb attaches to the
//    process and prints the stack of every thread. Then the process exits.
//
//   time ───────────────────────────────────────────────▶
//   start of the test       time limit      stacks printed
//       │                       │                 │
//       ├── the test runs ──────┼── lldb ─────────┤ exit
//                               ▲
//                       CTest sends the signal
//
// ThreadSanitizer, the tool that looks for errors between threads, cannot see
// all of these hangs. One is a thread that waits on a condition variable that
// nobody notifies. Another is a thread that joins a second one, while the
// second waits for the first.
//
// Property tests. Most tests check one example. A property test states what
// holds for every input of a domain, a set of values, and checks it on many
// inputs. FuzzTest, a library, makes the inputs up. An executable that has
// property tests (umbra_add_test's FUZZTEST) compiles this file with
// UMBRA_TEST_FUZZTEST. main() then registers each FUZZ_TEST with GoogleTest,
// which runs it as one of its tests.
//
// FuzzTest checks inputs for about a second per property test, which it calls
// its unit-test mode. The inputs look random, but they follow from a seed, the
// number that they start from. CTest sets the same seed on every run, in the
// environment variable FUZZTEST_PRNG_SEED. So a failure is there on the next
// run too. It prints the input that breaks the property, and the seed.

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

// Has lldb attach to this process and print the stack of every thread to
// stderr, and waits for lldb to end. CTest shows stderr with the test's output.
void PrintStacks() {
  // Linux may let only the ancestors of a process trace it. That is the setting
  // kernel.yama.ptrace_scope = 1, Ubuntu's default. lldb is a child of this
  // process, not an ancestor. This call lets any process of the user attach.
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

// Starts the thread that waits for kTimeoutSignal, prints the stacks and ends
// the process. First it blocks the signal on the calling thread. A thread
// starts with the signals blocked that its creator has blocked. So main calls
// this function before any other thread exists, and no other thread ever takes
// the signal. The processes that a test starts inherit the blocked signal too,
// such as lldb and umbra. Neither uses it.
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
  // The thread is set up before any test runs. A result too close to zero has
  // to become zero here, as it does in a render. Otherwise a test could pass on
  // results that a render never gets.
  umbra::base::thread::ConfigureThread();
  testing::InitGoogleTest(&argc, argv);
#ifdef UMBRA_TEST_FUZZTEST
  fuzztest::InitFuzzTest(&argc, &argv);
#endif
  return RUN_ALL_TESTS();
}
