// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the crash report is written; what a report holds, see
// crash_report.h.
//
// A signal handler runs at any point of the interrupted code, which may
// hold a lock or be inside malloc, so the report uses only calls that are
// safe there, as stack_trace.h describes. Only dladdr, for the symbol
// names, is outside the POSIX list: glibc takes the loader's lock there,
// which a dlopen in progress in another thread may hold, so a watchdog
// bounds the report: SIGALRM, ten seconds after it starts, ends the process
// with the fatal signal whether the report is done or not.
//
// Installing it:
//
// 1. Prepare what writing a stack needs and a handler cannot do
//    (PrepareStackTraces, stack_trace.h): the version text, the program's
//    path and the unwinder's tables.
// 2. Give the calling thread its alternate stack
//    (include/umbra/core/signal_stack.h), and install the handler
//    on each fatal signal with SA_ONSTACK, to run on that stack, and every
//    fatal signal blocked while it runs, so that a fault inside it is
//    delivered with nothing to catch it: the kernel ends the process with
//    the default action instead of entering the handler again.
//
// On a fatal signal, in the handler:
//
// 1. Claim the report with an atomic flag; a thread that finds it claimed
//    waits for the first report to end the process, for two seconds at
//    most, and then dies of its own signal. Start the watchdog.
// 2. Write the signal, its reason, the fault address and the program
//    counter, then the version line. The report starts with a newline,
//    which ends a progress line drawn in place.
// 3. Walk the stack and write its frames, then the objects they lie in
//    (stack_trace.h).
// 4. Restore the signal's default action and raise it again: delivered as
//    the handler returns, it dumps core and ends the process as it would
//    have without the report.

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
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <string_view>
#include <system_error>

#include "stack_trace.h"
#include "umbra/core/error.h"
#include "umbra/core/signal_stack.h"

namespace umbra {
namespace {

// The signals that end umbra with a report: an invalid memory access, an
// illegal instruction, a bus error, an arithmetic error and abort().
constexpr std::array kFatalSignals = {
    SIGSEGV, SIGILL, SIGBUS, SIGFPE, SIGABRT,
};

// How long a second crashing thread waits for the first report, in steps
// of 10 ms: two seconds.
constexpr int kWaitSteps = 200;

// How long a report may take before its watchdog ends the process anyway,
// in seconds: dladdr may wait for a dlopen in another thread.
constexpr unsigned kWatchdogSeconds = 10;

// Set by the first thread that reports; global, since the handler reaches
// nothing but globals.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<bool> reporting{false};

// The name of a fatal signal.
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

// Why a signal was sent, when a process sent it, from its si_code, or empty
// when the kernel sent it for a fault (signal(7)).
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

// Why `signal` was sent, from its si_code.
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

// The first lines: the signal, its reason, the addresses and the version.
void WriteHeader(ReportText& text, int signal, const siginfo_t& info,
                 const ucontext_t& context) {
  text.Append("\numbra crashed: ");
  text.Append(SignalName(signal));
  text.Append(": ");
  text.Append(Reason(signal, info.si_code));
  // A signal a process sent (si_code SI_USER, SI_TKILL, SI_QUEUE: zero or
  // below) has no fault address; its sender's process ID takes its place.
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

// Writes the report of `signal` on stderr.
void WriteReport(int signal, const siginfo_t& info, const ucontext_t& context) {
  // Static: the alternate stack is small, and only one thread reports.
  static Walk walk;
  static ObjectList objects;
  ReportText text;
  WriteHeader(text, signal, info, context);
  WalkStack(walk, context);
  text.Append("stack, innermost first:\n");
  WriteFrames(text, walk);
  objects.Add(walk);
  objects.Write(text);
}

// The fatal signal being reported, for the watchdog.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): above.
std::atomic<int> reported_signal{0};

// The watchdog's handler: ends the process with the reported signal, on
// whichever thread SIGALRM reaches.
void EndReport(int /*alarm*/) {
  RaiseDefault(reported_signal.load(std::memory_order_acquire));
}

// Has SIGALRM end the process with `signal` in kWatchdogSeconds, should the
// report not have ended it by then.
void StartWatchdog(int signal) {
  reported_signal.store(signal, std::memory_order_release);
  struct sigaction action{};
  action.sa_handler = EndReport;
  sigemptyset(&action.sa_mask);
  sigaction(SIGALRM, &action, nullptr);
  alarm(kWatchdogSeconds);
}

// Waits up to two seconds for the reporting thread to end the process.
void WaitForReport() {
  const timespec step{.tv_sec = 0, .tv_nsec = 10'000'000};
  for (int waited = 0; waited < kWaitSteps; ++waited) {
    nanosleep(&step, nullptr);
  }
}

// The handler of every fatal signal, with sigaction's signature.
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

std::expected<void, core::Error> InstallCrashReport() {
  PrepareStackTraces();
  core::ConfigureThreadSignalStack();
  struct sigaction action{};
  action.sa_sigaction = Report;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&action.sa_mask);
  for (const int signal : kFatalSignals) {
    sigaddset(&action.sa_mask, signal);
  }
  for (const int signal : kFatalSignals) {
    if (sigaction(signal, &action, nullptr) != 0) {
      return std::unexpected(
          core::Error(core::ErrorCode::kUnavailable,
                      std::format("cannot install the crash report: {}",
                                  std::generic_category().message(errno))));
    }
  }
  return {};
}

}  // namespace umbra
