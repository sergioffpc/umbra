// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How umbra gathers and writes the thread stacks. See thread_stacks.h for what
// a report holds, and when umbra writes one.
//
// A thread can walk only its own stack, and only while it runs, since a walk
// starts from the registers of the thread that makes it (stack_trace.h). The
// reporter is the thread that receives SIGUSR1 or SIGQUIT. It asks every other
// thread for its stack, with a signal sent to that thread alone. Each thread
// walks its own stack in its handler, as the crash report walks the crashing
// thread's stack. Only the reporter writes, so the threads' stacks never
// interleave. The threads speak to each other through atomics, not locks, since
// a handler that takes a lock could wait on the very code it interrupted.
//
// Signals and requests:
//
// - The handler of SIGUSR1 and SIGQUIT runs with both blocked. So a thread is
//   never asked again while it answers.
// - SA_RESTART resumes the calls the signal interrupts, where the kernel allows
//   it. The rest return EINTR, which umbra's calls retry (CONTRIBUTING.md).
// - The sender tells a request from a person's signal. A request is a SIGUSR1
//   that this process sent with rt_tgsigqueueinfo(2). Its si_code is SI_QUEUE,
//   and its value carries the request. A person's kill(1) is SI_USER.
// - SIGUSR1 is a standard signal, so the kernel holds one pending at most. A
//   thread may already have a request pending, because it blocks the signal.
//   That thread gets no second request, and stays "no answer". It ignores the
//   first request as too late once it takes it.
//
// Slots. Each listed thread gets a slot, a place for its answer. It holds a
// Walk and one atomic word. The word holds two things. The generation is the
// number of the report that asked: 1 for the first report, 2 for the second.
// The phase says how far the answer is:
//
//             the reporter      the thread         the thread
//             asks              takes it           is done
//   idle ────────────▶ asked ────────▶ walking ────────▶ walked
//     ▲                  │
//     └──────────────────┘
//      three seconds are over, or the thread has ended
//
// A later report may ask through the slot again once it is idle or walked. The
// request names the slot and the generation. On a request, the asked thread's
// handler does this:
// 1. Move the slot's word from asked to walking, for the request's generation,
//    with a compare-and-swap: one atomic step that changes the word only if it
//    still holds what is expected. A request that comes too late finds the word
//    changed, since the reporter has given up on it. The handler then ignores
//    the request. So a late answer never overwrites a slot that a later report
//    uses.
// 2. Walk the stack into the slot (WalkStack), and set the word to walked.
//
// The reporter's handler does this:
// 1. Claim the report with an atomic flag. A thread that finds the flag claimed
//    ignores a SIGUSR1. On a SIGQUIT, it waits up to ten seconds for the report
//    to end, then dies of SIGQUIT.
// 2. List the threads from /proc/self/task, with getdents64(2). opendir
//    allocates, which a handler cannot do.
// 3. Walk its own stack into its slot, and ask every other thread. A thread
//    that has ended since the listing is left out.
// 4. Wait, in 1 ms steps, until every asked thread has walked, or three seconds
//    have passed. Then move each word still asked back to idle.
// 5. Write the header, then each thread: its name from
//    /proc/self/task/<tid>/comm, then its frames or "no answer". Then write the
//    objects of all the frames (stack_trace.h).
// 6. On SIGQUIT, restore its default action and raise it again. That dumps core
//    and ends the process as it would have without the report. On SIGUSR1,
//    release the flag.
//
// The calls are those of signal-safety(7), plus three Linux system calls that
// only enter the kernel: getdents64, gettid and rt_tgsigqueueinfo. The
// exceptions are those stack_trace.h lists, which may wait on a lock:
//
// - Every thread may wait on the unwinder's lock. An asked thread that waits is
//   listed with no answer once three seconds pass.
// - The reporter alone looks up the names, so it may wait on the loader's lock
//   too. Its waits last until the holder lets go, such as a dlopen or an
//   exception being unwound. That is soon, unless the reporter interrupted a
//   thread that holds a lock the holder then needs.
//
// No watchdog bounds the reporter's waits, unlike the crash report's, because
// SIGUSR1 must not end the process. Ctrl-\ is bounded, though. A second
// Ctrl-\, while the first report hangs, ends the process after ten seconds
// (step 1), if another thread receives it.
//
// Where the report goes. A report goes to stderr. A process whose stderr is a
// pipe that its parent relays writes SIGQUIT's report elsewhere
// (WriteQuitStacksTo):
//
// - Ctrl-\ sends SIGQUIT to the parent too, which then relays nothing more. So
//   the report goes to the descriptor given, the terminal itself.
// - The parent writes a report of its own there. The reporter first waits for
//   the parent to end, so that the two reports do not mix. A pipe with no
//   reader left tells it so: poll(2) then reports an error on the write end.
//   The wait lasts five seconds at most.
// - A parent that still reads after the wait did not get the signal. It still
//   relays the pipe, so the report goes to stderr after all.
// - A shell says how a command died as soon as the command has. The reporter
//   gives that line 200 ms, so that it does not land in the report.

#include "thread_stacks.h"

// getdents64 and gettid are glibc's. open, sigaction, clock_gettime and
// syscall are POSIX's or Linux's, which <csignal> and <ctime> do not
// declare.
#include <dirent.h>
#include <fcntl.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <signal.h>
#include <sys/poll.h>
#include <sys/syscall.h>
// NOLINTNEXTLINE(modernize-deprecated-headers): see above.
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>

#include "stack_trace.h"
#include "umbra/base/core/error.h"

namespace umbra {
namespace {

// glibc's <signal.h>, <unistd.h> and <dirent.h> declare siginfo_t,
// ucontext_t, pid_t, ssize_t and dirent64 through internal headers.
// NOLINTBEGIN(misc-include-cleaner): see above.

// The most threads a report lists. The report counts the rest.
constexpr std::size_t kMaxThreads = 256;

// How long the reporter waits for every thread to answer, in all.
constexpr std::chrono::nanoseconds kAnswerWait = std::chrono::seconds(3);

// How often the reporter looks for answers, every millisecond.
constexpr timespec kAnswerStep{.tv_sec = 0, .tv_nsec = 1'000'000};

// How long a SIGQUIT waits for the report in progress to end, in steps of
// 10 ms. After the 1000 steps, ten seconds, it ends the process anyway.
constexpr int kQuitWaitSteps = 1000;

// How long SIGQUIT's report waits for the reader of stderr to end, when the
// report goes elsewhere (WriteQuitStacksTo).
constexpr std::chrono::nanoseconds kReaderWait = std::chrono::seconds(5);

// How long SIGQUIT's report then waits for the shell to say how the reader
// died.
constexpr timespec kShellWait{.tv_sec = 0, .tv_nsec = 200'000'000};

// The number of low bits of a request's value that give the slot. The
// generation is in the bits above.
constexpr unsigned kSlotBits = 16;

// Where a slot's request stands, in the two low bits of its word.
enum class Phase : std::uint8_t {
  // Asked by no report in progress.
  kIdle = 0,
  // Asked, not yet answered.
  kAsked = 1,
  // Being walked by its thread.
  kWalking = 2,
  // Walked: its Walk holds the thread's stack.
  kWalked = 3,
};

// A slot's word: the generation of the report that asked the slot, shifted
// above `phase`.
constexpr std::uint64_t Word(std::uint64_t generation, Phase phase) {
  return (generation << 2U) | static_cast<std::uint64_t>(phase);
}

// The phase in a slot's word.
constexpr Phase PhaseOf(std::uint64_t word) {
  return static_cast<Phase>(word & 3U);
}

// One listed thread: its ID, its request, and its stack once walked. A slot
// outlives a report, so a late answer can still land in it.
struct Slot {
  // The thread listed in the slot, or 0 when the thread had ended before
  // it was asked.
  pid_t tid = 0;
  // The generation of the last report that listed a thread in the slot.
  std::uint64_t listed_in = 0;
  // The generation and phase of the slot's request (Word).
  std::atomic<std::uint64_t> word{Word(0, Phase::kIdle)};
  // The thread's stack, once the phase is walked.
  Walk walk;
};

// The threads of the process, as listed: the first `count` of `tids`, and
// how many there were in all.
struct Threads {
  // The IDs listed. Only the first `count` hold a thread.
  std::array<pid_t, kMaxThreads> tids{};
  // How many of `tids` are listed.
  std::size_t count = 0;
  // How many threads /proc/self/task held, listed or not.
  std::size_t total = 0;
  // How many of the listed threads got a slot, and are written.
  std::size_t slotted = 0;
};

// The report's state. It is global, since a handler reaches nothing but
// globals. The reporter alone writes it, except the slots' words.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): above.
std::array<Slot, kMaxThreads> slots;
Threads threads;
ObjectList objects;
// The generation of the report in progress, or of the last one.
std::uint64_t generation = 0;
// Set while a report is in progress.
std::atomic<bool> reporting{false};
// The file descriptor SIGQUIT's report is written to (WriteQuitStacksTo).
std::atomic<int> quit_output{STDERR_FILENO};
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
static_assert(std::atomic<int>::is_always_lock_free);

// The name of `signal`, SIGUSR1 or SIGQUIT.
std::string_view SignalName(int signal) {
  return signal == SIGQUIT ? "SIGQUIT" : "SIGUSR1";
}

// The monotonic clock's time. clock_gettime is safe in a signal handler,
// and gives seconds and nanoseconds.
std::chrono::nanoseconds Now() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return std::chrono::seconds(now.tv_sec) +
         std::chrono::nanoseconds(now.tv_nsec);
}

// The thread ID that `name`, an entry of /proc/self/task, gives. Returns
// nullopt for "." and "..".
std::optional<pid_t> ParseTid(std::span<const std::byte> name) {
  pid_t tid = 0;
  for (const std::byte byte : name) {
    const auto digit = static_cast<char>(byte);
    if (digit == '\0') {
      break;
    }
    if (digit < '0' || digit > '9') {
      return std::nullopt;
    }
    tid = (tid * 10) + (digit - '0');
  }
  return tid == 0 ? std::nullopt : std::optional(tid);
}

// The offset of a directory entry's name in the dirent64 that holds it.
constexpr std::size_t kNameOffset = offsetof(dirent64, d_name);

// The size of the first directory entry in `entries`, its d_reclen. Returns
// 0 when `entries` do not hold a whole entry.
std::size_t EntrySize(std::span<const std::byte> entries) {
  constexpr std::size_t kLengthOffset = offsetof(dirent64, d_reclen);
  std::array<std::byte, sizeof(dirent64::d_reclen)> length{};
  if (entries.size() <= kNameOffset) {
    return 0;
  }
  std::ranges::copy(entries.subspan(kLengthOffset, length.size()),
                    length.begin());
  const auto size = static_cast<std::size_t>(
      std::bit_cast<decltype(dirent64::d_reclen)>(length));
  return size > kNameOffset && size <= entries.size() ? size : 0;
}

// Adds thread `tid` to `threads`. Once `threads` is full, only counts it.
void AddThread(pid_t tid) {
  if (threads.count < threads.tids.size()) {
    threads.tids.at(threads.count) = tid;
    ++threads.count;
  }
  ++threads.total;
}

// Adds the threads of the directory entries in `entries`, as getdents64
// returns them. Each entry is a dirent64 of d_reclen bytes, with its name
// at d_name.
void AddThreads(std::span<const std::byte> entries) {
  for (std::size_t size = EntrySize(entries); size != 0;
       size = EntrySize(entries)) {
    if (const auto tid =
            ParseTid(entries.subspan(kNameOffset, size - kNameOffset))) {
      AddThread(*tid);
    }
    entries = entries.subspan(size);
  }
}

// Lists the threads of the process into `threads`. Leaves it empty when
// /proc/self/task cannot be opened.
void ListThreads() {
  threads = Threads{};
  constexpr int kFlags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open is variadic.
  const int directory = open("/proc/self/task", kFlags);
  if (directory < 0) {
    return;
  }
  alignas(dirent64) static std::array<std::byte, 4096> entries;
  while (true) {
    const ssize_t size = getdents64(directory, entries.data(), entries.size());
    if (size < 0 && errno == EINTR) {
      continue;
    }
    if (size <= 0) {
      break;
    }
    AddThreads(std::span(entries).first(static_cast<std::size_t>(size)));
  }
  close(directory);
}

// Whether a listed thread is there to answer.
enum class Asked : std::uint8_t {
  // The thread walks its stack, or has walked it.
  kAnswering,
  // The thread ended after it was listed.
  kEnded,
};

// Asks thread `tid` for its stack, into slot `index`. The request carries
// the slot and the generation in its value.
Asked Ask(pid_t tid, std::size_t index) {
  siginfo_t info{};
  info.si_signo = SIGUSR1;
  info.si_code = SI_QUEUE;
  info.si_pid = getpid();
  info.si_uid = getuid();
  info.si_value.sival_ptr = std::bit_cast<void*>(static_cast<std::uintptr_t>(
      (generation << kSlotBits) | static_cast<std::uint64_t>(index)));
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): syscall(2) is variadic.
  return syscall(SYS_rt_tgsigqueueinfo, getpid(), tid, SIGUSR1, &info) == 0
             ? Asked::kAnswering
             : Asked::kEnded;
}

// Has the thread of `slot`, at `index`, walk its stack into the slot. The
// calling thread, `self`, walks at once, from `context`. Any other thread
// gets a request.
Asked AskOrWalk(Slot& slot, std::size_t index, pid_t self,
                const ucontext_t& context) {
  if (slot.tid == self) {
    WalkStack(slot.walk, context);
    slot.word.store(Word(generation, Phase::kWalked),
                    std::memory_order_release);
    return Asked::kAnswering;
  }
  slot.word.store(Word(generation, Phase::kAsked), std::memory_order_release);
  const Asked asked = Ask(slot.tid, index);
  if (asked == Asked::kEnded) {
    slot.word.store(Word(generation, Phase::kIdle), std::memory_order_release);
  }
  return asked;
}

// Gives each listed thread a slot, and has the thread walk its stack there
// (AskOrWalk). Skips the slots still being walked for an earlier report.
// Returns how many threads answer or may answer, the caller included.
std::size_t AskThreads(const ucontext_t& context) {
  const pid_t self = gettid();
  std::size_t living = 0;
  std::size_t index = 0;
  for (const pid_t tid : std::span(threads.tids).first(threads.count)) {
    // An earlier report may have given up on a thread that still walks its
    // slot. That slot stays with that thread, and the next slot is taken.
    while (index < slots.size() &&
           PhaseOf(slots.at(index).word.load(std::memory_order_acquire)) ==
               Phase::kWalking) {
      ++index;
    }
    if (index == slots.size()) {
      break;
    }
    Slot& slot = slots.at(index);
    slot.tid = tid;
    slot.listed_in = generation;
    ++threads.slotted;
    if (AskOrWalk(slot, index, self, context) == Asked::kAnswering) {
      ++living;
    } else {
      slot.tid = 0;
    }
    ++index;
  }
  return living;
}

// Whether every slot this report asked has been walked. No slot of this
// generation is still asked, or being walked.
bool HasEveryThreadAnswered() {
  return std::ranges::none_of(std::span(slots), [](const Slot& slot) {
    const std::uint64_t word = slot.word.load(std::memory_order_acquire);
    return word == Word(generation, Phase::kAsked) ||
           word == Word(generation, Phase::kWalking);
  });
}

// Waits up to kAnswerWait for every asked thread to answer. Then moves the
// requests left unanswered back to idle.
void AwaitAnswers() {
  const std::chrono::nanoseconds deadline = Now() + kAnswerWait;
  while (!HasEveryThreadAnswered() && Now() < deadline) {
    nanosleep(&kAnswerStep, nullptr);
  }
  for (Slot& slot : std::span(slots)) {
    std::uint64_t asked = Word(generation, Phase::kAsked);
    slot.word.compare_exchange_strong(asked, Word(generation, Phase::kIdle),
                                      std::memory_order_acq_rel);
  }
}

// The path of thread `tid`'s name, /proc/self/task/<tid>/comm, with a
// terminating null.
std::array<char, 64> NamePath(pid_t tid) {
  constexpr std::string_view kPrefix = "/proc/self/task/";
  constexpr std::string_view kSuffix = "/comm";
  std::array<char, 16> digits{};
  std::size_t first = digits.size();
  for (auto value = static_cast<unsigned>(tid);
       first == digits.size() || value != 0; value /= 10) {
    --first;
    digits.at(first) = static_cast<char>('0' + (value % 10));
  }
  std::array<char, 64> path{};
  std::size_t size = 0;
  const std::array parts = {
      kPrefix,
      std::string_view(digits.data(), digits.size()).substr(first),
      kSuffix,
  };
  for (const std::string_view part : parts) {
    std::ranges::copy(part, std::span(path).subspan(size).begin());
    size += part.size();
  }
  return path;
}

// The name of thread `tid`, read into `name`, without its newline. Empty
// when the thread has ended.
std::string_view ReadName(pid_t tid, std::array<char, 16>& name) {
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): open is variadic.
  const int file = open(NamePath(tid).data(), O_RDONLY | O_CLOEXEC);
  if (file < 0) {
    return {};
  }
  const ssize_t length = read(file, name.data(), name.size());
  close(file);
  const std::string_view text(
      name.data(), length > 0 ? static_cast<std::size_t>(length) : 0);
  return text.ends_with('\n') ? text.substr(0, text.size() - 1) : text;
}

// Writes the first line: the version, the threads, `signal`, the process
// and the time of day. The time is in UTC, since localtime_r reads the time
// zone, which a handler cannot do.
void WriteHeader(ReportText& text, int signal, std::size_t living) {
  constexpr std::size_t kDay = 24UZ * 60 * 60;
  timespec now{};
  clock_gettime(CLOCK_REALTIME, &now);
  const auto seconds = static_cast<std::size_t>(now.tv_sec) % kDay;
  text.Append("\numbra ");
  text.Append(VersionText());
  text.Append(": stacks of ");
  text.AppendDecimal(living + (threads.total - threads.slotted));
  text.Append(" threads on ");
  text.Append(SignalName(signal));
  text.Append(", pid ");
  text.AppendDecimal(static_cast<std::size_t>(getpid()));
  text.Append(", ");
  text.AppendTwoDigits(seconds / 3600);
  text.Append(":");
  text.AppendTwoDigits(seconds / 60 % 60);
  text.Append(":");
  text.AppendTwoDigits(seconds % 60);
  text.Append(" UTC\n");
}

// Writes the thread of `slot`: its ID, its name, and its frames or "no
// answer". Adds the frames' objects to `objects`.
void WriteThread(ReportText& text, const Slot& slot) {
  std::array<char, 16> buffer{};
  text.Append("thread ");
  text.AppendDecimal(static_cast<std::size_t>(slot.tid));
  text.Append(" (");
  text.Append(ReadName(slot.tid, buffer));
  text.Append(")");
  if (slot.word.load(std::memory_order_acquire) !=
      Word(generation, Phase::kWalked)) {
    text.Append(": no answer\n");
    return;
  }
  text.Append(":\n");
  WriteFrames(text, slot.walk);
  objects.Add(slot.walk);
}

// Whether no process reads stderr, a pipe, within kReaderWait. A pipe that
// no process reads has an error on its write end, which poll reports
// whatever events it is asked for. Once the reader has ended, the wait goes
// on for kShellWait.
bool HasReaderEndedWithinWait() {
  constexpr std::chrono::nanoseconds kMillisecond =
      std::chrono::milliseconds(1);
  const std::chrono::nanoseconds deadline = Now() + kReaderWait;
  pollfd waited{.fd = STDERR_FILENO, .events = 0, .revents = 0};
  for (auto left = kReaderWait; left > kMillisecond; left = deadline - Now()) {
    // A wait that a signal interrupts starts again, for the time left.
    if (poll(&waited, 1, static_cast<int>(left / kMillisecond)) > 0) {
      nanosleep(&kShellWait, nullptr);
      return true;
    }
  }
  return false;
}

// The file descriptor the report of `signal` is written to, which may take
// a wait to learn. It is stderr, except for a SIGQUIT whose report
// WriteQuitStacksTo sent elsewhere. That report first waits for the reader
// of stderr to end (HasReaderEndedWithinWait). A reader that still reads
// relays the report, so the report then goes to stderr.
int AwaitOutputOf(int signal) {
  const int output = quit_output.load(std::memory_order_relaxed);
  if (signal != SIGQUIT || output == STDERR_FILENO ||
      !HasReaderEndedWithinWait()) {
    return STDERR_FILENO;
  }
  return output;
}

// Gathers and writes the stacks of every thread, for `signal`. The calling
// thread received the signal at `context`.
void WriteReport(int signal, const ucontext_t& context) {
  ++generation;
  ListThreads();
  const std::size_t living = AskThreads(context);
  AwaitAnswers();
  objects = ObjectList();
  ReportText text(AwaitOutputOf(signal));
  WriteHeader(text, signal, living);
  for (const Slot& slot : std::span(slots)) {
    if (slot.listed_in == generation && slot.tid != 0) {
      WriteThread(text, slot);
    }
  }
  if (threads.total > threads.slotted) {
    text.Append("... (");
    text.AppendDecimal(threads.total - threads.slotted);
    text.Append(" more threads not shown)\n");
  }
  objects.Write(text);
}

// Whether `info` is a request of a report in progress: a SIGUSR1 that this
// process queued.
bool IsRequest(int signal, const siginfo_t& info) {
  return signal == SIGUSR1 && info.si_code == SI_QUEUE &&
         info.si_pid == getpid();
}

// Answers the request in `info`, from a thread stopped at `context`.
// Ignores a request that names no slot, or that the reporter gave up on.
void Answer(const siginfo_t& info, const ucontext_t& context) {
  const auto request = std::bit_cast<std::uintptr_t>(info.si_value.sival_ptr);
  const std::size_t index = request & ((1U << kSlotBits) - 1);
  const std::uint64_t asked_by = request >> kSlotBits;
  if (index >= slots.size()) {
    return;
  }
  Slot& slot = slots.at(index);
  std::uint64_t asked = Word(asked_by, Phase::kAsked);
  if (!slot.word.compare_exchange_strong(asked, Word(asked_by, Phase::kWalking),
                                         std::memory_order_acq_rel)) {
    return;
  }
  WalkStack(slot.walk, context);
  slot.word.store(Word(asked_by, Phase::kWalked), std::memory_order_release);
}

// Handles a SIGQUIT during a report. Waits for the report to end, for
// kQuitWaitSteps at most, then ends the process with SIGQUIT.
void QuitAfterReport() {
  const timespec step{.tv_sec = 0, .tv_nsec = 10'000'000};
  for (int waited = 0;
       waited < kQuitWaitSteps && reporting.load(std::memory_order_acquire);
       ++waited) {
    nanosleep(&step, nullptr);
  }
  RaiseDefault(SIGQUIT);
}

// The handler of SIGUSR1 and SIGQUIT, with sa_sigaction's signature.
// Answers a request, writes a report, or waits on one. Keeps errno as the
// interrupted code left it.
// NOLINTNEXTLINE(misc-const-correctness): sa_sigaction's signature.
void OnSignal(int signal, siginfo_t* info, void* context) {
  const int saved_errno = errno;
  const auto& stopped = *static_cast<const ucontext_t*>(context);
  if (IsRequest(signal, *info)) {
    Answer(*info, stopped);
  } else if (!reporting.exchange(true, std::memory_order_acq_rel)) {
    WriteReport(signal, stopped);
    if (signal == SIGQUIT) {
      RaiseDefault(SIGQUIT);
    } else {
      reporting.store(false, std::memory_order_release);
    }
  } else if (signal == SIGQUIT) {
    QuitAfterReport();
  }
  errno = saved_errno;
}

// NOLINTEND(misc-include-cleaner)

}  // namespace

void WriteQuitStacksTo(int output) {
  quit_output.store(output, std::memory_order_relaxed);
}

std::expected<void, base::core::Error> InstallThreadStacks() {
  PrepareStackTraces();
  struct sigaction action {};
  action.sa_sigaction = OnSignal;
  action.sa_flags = SA_SIGINFO | SA_RESTART;
  sigemptyset(&action.sa_mask);
  sigaddset(&action.sa_mask, SIGUSR1);
  sigaddset(&action.sa_mask, SIGQUIT);
  for (const int signal : {SIGUSR1, SIGQUIT}) {
    if (sigaction(signal, &action, nullptr) != 0) {
      return std::unexpected(base::core::Error(
          base::core::ErrorCode::kUnavailable,
          std::format("cannot install the thread stacks: {}",
                      std::generic_category().message(errno))));
    }
  }
  return {};
}

}  // namespace umbra
