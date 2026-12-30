// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra writes the crash report. See crash_report.h for what a report
// holds.
//
// A signal handler stops a thread in the middle of anything, so it may only
// use signal-safe calls (stack_trace.h). The report makes a few others, and
// those may wait for a lock that another thread holds. A watchdog bounds the
// wait. It is the signal SIGALRM, which the kernel sends the process ten
// seconds after the report starts. Its handler, EndReport, raises the fatal
// signal again, with its default action, and the process ends.
//
// The kernel picks the thread that the alarm stops, and it prefers the main
// thread. That may be the very thread whose report hangs. The fatal signals are
// blocked there while the report runs. A fatal signal raised there waits until
// the report returns, which a hung report never does. So EndReport also
// unblocks the signal on its own thread. The kernel then delivers it at once,
// whichever thread the alarm stopped.
//
// A process starts with the signals blocked that its parent had blocked, and so
// does each thread it creates (signal(7)). If the parent of umbra had SIGALRM
// blocked, the alarm would wait forever, and a hung report would never end. So
// the thread that reports unblocks SIGALRM as it starts the watchdog. One
// thread is enough, since the alarm goes to the process, and the kernel gives
// it to any thread that does not block it.
//
// One process outlives even that: the first process of a container, whose
// process ID is 1. The kernel ignores the default action of a signal that this
// process sends itself. umbra is that process in its own image. So EndReport
// last exits with 128 plus the signal's number, the status a shell shows for
// the signal.
//
// Installing the report:
// 1. Prepare what writing a stack needs and a handler cannot do
//    (PrepareStackTraces, stack_trace.h). That is the version text, the
//    program's path, the symbolizer and the unwinder's tables.
// 2. Give the calling thread its alternate signal stack, so that a stack
//    overflow is reported too (include/umbra/base/thread/signal_stack.h).
// 3. Install the handler on each fatal signal:
//    a. The flag SA_ONSTACK makes the handler run on the alternate stack.
//    b. Every fatal signal is blocked while the handler runs. A fault inside
//       the handler then finds nothing to catch it. The kernel ends the process
//       with the default action, and does not enter the handler again.
//
// On a fatal signal, the handler does this:
// 1. Claim the report with an atomic flag, and start the watchdog. A thread
//    that finds the flag claimed waits up to two seconds for the first report
//    to end the process. Then it dies of its own signal.
// 2. Write the signal, its reason, the fault address and the program counter,
//    then the version line. The report starts with a newline, which ends a
//    progress line drawn in place (stderr_output.h).
// 3. Walk the stack and write its frames, then the objects they lie in
//    (stack_trace.h).
// 4. Restore the signal's default action, and raise the signal again. It is
//    blocked until the handler returns. Then the kernel delivers it, dumps core
//    and ends the process, as it would have without the report.

#include "crash_report.h"

// sigaction, sigaltstack and the SA_ flags are POSIX's, which <csignal>
// does not declare.
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): nanosleep is POSIX's.
#include <time.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string_view>
#include <system_error>

#include "stack_trace.h"
#include "umbra/base/core/error.h"
#include "umbra/base/thread/signal_stack.h"

namespace umbra {
namespace {

// The signals that end umbra with a report: an invalid memory access, an
// illegal instruction, a bus error, an arithmetic error and abort().
constexpr std::array kFatalSignals = {
    SIGSEGV, SIGILL, SIGBUS, SIGFPE, SIGABRT,
};

// How long a second crashing thread waits for the first report, in steps
// of 10 ms. The 200 steps make two seconds.
constexpr int kWaitSteps = 200;

// How long a report may take before its watchdog goes off (StartWatchdog).
// The report may wait for a dlopen in another thread (stack_trace.h).
constexpr std::chrono::seconds kWatchdog{10};

// What a shell adds to a signal's number for the exit status of a process that
// the signal ended.
constexpr int kSignalStatus = 128;

// Whether a thread has claimed the report. The first thread that reports
// sets it. It is global, since the handler reaches nothing but globals.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<bool> reporting{false};

// The name of a fatal signal, as in "SIGSEGV". Any signal outside
// kFatalSignals' first four reads as SIGABRT.
std::string_view SignalName(int signal) {
  switch (signal) {
    case SIGSEGV:
      return "SIGSEGV";
    case SIGILL:
      return "SIGILL";
    case SIGBUS:
      return "SIGBUS";
    case SIGFPE:
      return "SIGFPE";
    default:
      return "SIGABRT";
  }
}

// Who sent a signal, from its si_code (sigaction(2)), when the si_code says no
// more than that. Empty when it names a fault, such as an address that is not
// mapped.
std::string_view SenderReason(int code) {
  switch (code) {
    case SI_USER:
      return "sent by kill";
    case SI_TKILL:
      return "sent by tkill or raise";
    case SI_QUEUE:
      return "sent by sigqueue";
    case SI_KERNEL:
      return "sent by the kernel";
    default:
      return {};
  }
}

// Why the kernel sent SIGSEGV, from its si_code.
std::string_view SegvReason(int code) {
  switch (code) {
    case SEGV_MAPERR:
      return "address not mapped to object";
    case SEGV_ACCERR:
      return "invalid permissions for mapped object";
    default:
      return "invalid memory access";
  }
}

// Why the kernel sent SIGBUS, from its si_code.
std::string_view BusReason(int code) {
  switch (code) {
    case BUS_ADRALN:
      return "invalid address alignment";
    case BUS_ADRERR:
      return "nonexistent physical address";
    case BUS_OBJERR:
      return "object-specific hardware error";
    default:
      return "bus error";
  }
}

// Why the kernel sent SIGILL, from its si_code.
std::string_view IllReason(int code) {
  switch (code) {
    case ILL_ILLOPC:
      return "illegal opcode";
    case ILL_ILLOPN:
      return "illegal operand";
    case ILL_PRVOPC:
      return "privileged opcode";
    default:
      return "illegal instruction";
  }
}

// Why the kernel sent SIGFPE, from its si_code.
std::string_view FpeReason(int code) {
  switch (code) {
    case FPE_INTDIV:
      return "integer divide by zero";
    case FPE_INTOVF:
      return "integer overflow";
    case FPE_FLTDIV:
      return "floating-point divide by zero";
    default:
      return "arithmetic error";
  }
}

// Why `signal` was sent, from its si_code: its sender (SenderReason), or else
// the fault that the thread made.
std::string_view Reason(int signal, int code) {
  if (const std::string_view sender = SenderReason(code); !sender.empty()) {
    return sender;
  }
  switch (signal) {
    case SIGSEGV:
      return SegvReason(code);
    case SIGBUS:
      return BusReason(code);
    case SIGILL:
      return IllReason(code);
    case SIGFPE:
      return FpeReason(code);
    default:
      return "abort";
  }
}

// glibc's <signal.h> and <unistd.h> declare siginfo_t, ucontext_t, stack_t
// and ssize_t through internal headers.
// NOLINTBEGIN(misc-include-cleaner): see above.

// Writes the report's first lines: the signal, its reason, the addresses
// and the version.
void WriteHeader(ReportText& text, int signal, const siginfo_t& info,
                 const ucontext_t& context) {
  text.Append("\numbra crashed: ");
  text.Append(SignalName(signal));
  text.Append(": ");
  text.Append(Reason(signal, info.si_code));
  // A signal a process sent has an si_code of zero or below: SI_USER,
  // SI_TKILL or SI_QUEUE. It has no fault address. The sender's process ID
  // takes its place.
  if (info.si_code <= 0) {
    text.Append("\n  sent by process ");
    text.AppendDecimal(static_cast<std::size_t>(info.si_pid));
  } else {
    text.Append("\n  fault address ");
    text.AppendHex(std::bit_cast<std::uintptr_t>(info.si_addr));
  }
  text.Append(", pc ");
  text.AppendHex(ProgramCounter(context));
  text.Append("\numbra version ");
  text.Append(VersionText());
  text.Append("\n");
}

// Writes the report of `signal` on stderr: the header, the frames and the
// objects.
void WriteReport(int signal, const siginfo_t& info, const ucontext_t& context) {
  // Static, since the alternate stack is small and only one thread reports.
  static Walk walk;
  static ObjectList objects;
  ReportText text(STDERR_FILENO);
  WriteHeader(text, signal, info, context);
  WalkStack(walk, context);
  text.Append("stack, innermost first:\n");
  WriteFrames(text, walk);
  objects.Add(walk);
  objects.Write(text);
}

// The fatal signal the report is for. The watchdog raises it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<int> reported_signal{0};

// Unblocks `signal` on the calling thread. The kernel delivers at once one that
// waits there.
void Unblock(int signal) {
  sigset_t unblocked;
  sigemptyset(&unblocked);
  sigaddset(&unblocked, signal);
  pthread_sigmask(SIG_UNBLOCK, &unblocked, nullptr);
}

// The watchdog's handler, on whichever thread SIGALRM reaches. Ends the process
// with the default action of the reported signal, or with its exit status where
// the kernel ignores that action. Does not return.
//
// RaiseDefault comes before the unblock, because it also restores the default
// action. A signal of the same number may already be waiting on this thread. If
// the unblock came first, the kernel would deliver that signal to Report, which
// is still its handler.
void EndReport(int /*alarm*/) {
  const int signal = reported_signal.load(std::memory_order_acquire);
  RaiseDefault(signal);
  Unblock(signal);
  // Reached by process 1 of a container alone.
  _exit(kSignalStatus + signal);
}

// Has the kernel send SIGALRM in kWatchdog, for EndReport to end the process
// with `signal`. A report that ends sooner ends the process, and the alarm
// with it.
//
// umbra may have started with SIGALRM blocked. One sent to it since then still
// waits, and would end the report before its first line once the signal is
// unblocked. So the steps go in this order:
// 1. Cancel any alarm that the parent set before it started umbra. It would
//    come at a time of its own.
// 2. Ignore SIGALRM. The kernel then drops the one that waits.
// 3. Install EndReport.
// 4. Set the alarm. EndReport is there already, so the alarm reaches it even
//    when the process is paused here for longer than kWatchdog.
// 5. Unblock SIGALRM on this thread.
void StartWatchdog(int signal) {
  reported_signal.store(signal, std::memory_order_release);
  alarm(0);
  struct sigaction action {};
  sigemptyset(&action.sa_mask);
  action.sa_handler = SIG_IGN;
  sigaction(SIGALRM, &action, nullptr);
  action.sa_handler = EndReport;
  sigaction(SIGALRM, &action, nullptr);
  // alarm takes its time as whole seconds.
  alarm(static_cast<unsigned>(kWatchdog.count()));
  Unblock(SIGALRM);
}

// Waits up to two seconds for the reporting thread to end the process.
void WaitForReport() {
  const timespec step{.tv_sec = 0, .tv_nsec = 10'000'000};
  for (int waited = 0; waited < kWaitSteps; ++waited) {
    nanosleep(&step, nullptr);
  }
}

// The handler of every fatal signal, with sa_sigaction's signature. Keeps
// errno as the interrupted code left it.
// NOLINTNEXTLINE(misc-const-correctness): sa_sigaction's signature.
void Report(int signal, siginfo_t* info, void* context) {
  const int saved_errno = errno;
  if (reporting.exchange(true, std::memory_order_acq_rel)) {
    WaitForReport();
  } else {
    StartWatchdog(signal);
    WriteReport(signal, *info, *static_cast<const ucontext_t*>(context));
  }
  RaiseDefault(signal);
  errno = saved_errno;
}

// NOLINTEND(misc-include-cleaner)

}  // namespace

std::expected<void, base::core::Error> InstallCrashReport() {
  PrepareStackTraces();
  base::thread::ConfigureThreadSignalStack();
  struct sigaction action {};
  action.sa_sigaction = Report;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&action.sa_mask);
  for (const int signal : kFatalSignals) {
    sigaddset(&action.sa_mask, signal);
  }
  for (const int signal : kFatalSignals) {
    if (sigaction(signal, &action, nullptr) != 0) {
      return std::unexpected(base::core::Error(
          base::core::ErrorCode::kUnavailable,
          std::format("cannot install the crash report: {}",
                      std::generic_category().message(errno))));
    }
  }
  return {};
}

}  // namespace umbra
