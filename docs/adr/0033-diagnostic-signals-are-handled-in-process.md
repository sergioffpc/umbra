# Diagnostic signals are handled in-process

Revised by docs/adr/0034-stack-reports-name-their-functions.md: each frame
of the report, and of the crash report, is written with the function it
lies in. Abseil's symbolizer reads that function from the object's symbol
table.

Revised by #1078: the render node that `umbra render` forks writes its
SIGQUIT report on the terminal itself when its stderr is a pipe to its
coordinator
(docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md).

A running umbra shows where its threads are when it receives a signal. It
writes the report on stderr:

- SIGUSR1 asks for the report, and umbra carries on.
- SIGQUIT (Ctrl+\ in the terminal) asks for the same report, and then ends
  umbra.

Before this, seeing where a render that seems stuck is working took a
debugger attached from outside (`lldb -p`). Every thread was named `umbra`.
The handler is installed in `main`, beside the crash report of the fatal
signals, so that it covers every command (`apps/umbra/thread_stacks.h`).

## The two signals

- **SIGUSR1 reports and carries on.** It suits a process without a
  terminal, a worker or a container. `pkill -USR1 -x umbra`
  reaches it without its process ID. umbra ignores a SIGUSR1 that arrives
  while a report is being written.
- **SIGQUIT reports and dies of the signal**, as a Go program does. umbra
  restores the default action and raises the signal again. So umbra dumps
  core, and the shell's exit status is 131. Ctrl+\ reaches the umbra in the
  foreground without its process ID. Ctrl+\ stays the way to end a umbra
  that no longer answers Ctrl+C, now with the stacks of where it hung. A
  SIGQUIT that arrives during a report ends the process once that report is
  done.
- A crash during a report wins: the crash report handles it as usual.

The report holds, in order:

1. the version, build and CPU, the process ID and the time;
2. every thread, by its ID, its name and its stack;
3. the build IDs of the objects the frames lie in.

The report writes the build IDs as the crash report does, so that the same
symbolizing command reads both (CONTRIBUTING.md). The report holds no run
state: no phase, frame or progress.

## Every thread walks its own stack

A thread can unwind only its own stack. So the thread that receives the
signal asks every other thread for its stack:

1. The first thread lists the other threads from `/proc/self/task`.
2. It sends each one a signal for that thread alone (`rt_tgsigqueueinfo`).
3. Each thread walks its stack into a slot of its own.
4. The first thread writes all the slots once every thread has answered, or
   once three seconds have passed. It lists a thread that has not answered
   as `no answer`.

No lock is taken, and only the first thread writes, so the output never
interleaves. Everything runs in signal handlers. They make only
async-signal-safe calls, except `dladdr`, as in the crash report.

The walk starts from the registers the signal interrupted, not from the
handler. A walk through the kernel's sigreturn trampoline goes wrong in two
ways:

- LLVM's libunwind applies the call frame information of the instruction
  before the interrupted one.
- On arm64, it authenticates a signed return address with the wrong
  modifier. That faults on a CPU with FEAT_FPAC.

The crash report walks the same way.

## Thread names

umbra names each thread it starts after what it does (`accept`,
`progress`, `device-0`). Every such thread first calls
`core::ConfigureThread(name)`, which sets the name. umbra names oneTBB's
workers `tbb-worker-<n>`. A `tbb::task_scheduler_observer` does it, on the
main thread's implicit arena and on each CPU device's arena. A oneTBB
worker that only ever serves another thread's implicit arena, or a
library's own arena, keeps the name `umbra`. The main thread keeps the
program's name. That name is the process's, and the one `pkill -x umbra`
matches. `top -H`, a debugger and the report show the names.

## Interrupted system calls

The handler is installed with `SA_RESTART`. Even so, `poll`, `epoll_wait`,
`select`, `nanosleep` and socket calls with a timeout return `EINTR`. Every
blocking call umbra makes itself retries on `EINTR` instead of failing. So
asking for the stacks never breaks a connection or a render
(CONTRIBUTING.md, "Interrupted system calls").

## Considered options

- **ptrace from a helper process.** A thread cannot ptrace its own
  process, so a helper would be needed. LLVM's libunwind unwinds only the
  local process. So remote unwinding would need a new dependency
  (libunwind-ptrace or elfutils' libdw). And it would add nothing over
  `lldb -p`.
- **SIGQUIT with its default action only.** Ctrl+\ would end a hung umbra
  without telling where it hung.
- **Periodic sampling.** It is `perf`'s job. The report is one snapshot
  per signal.

## Consequences

- SIGUSR1 and SIGQUIT are umbra's own. A library that installs a handler
  on either would replace the report.
- A signal can arrive in the first milliseconds of a process, before
  `main` installs the handler. Such a signal still has its default action:
  SIGUSR1 ends umbra.
- Code that blocks SIGUSR1 in a thread leaves that thread `no answer`.
- Each new blocking call must retry `EINTR`. Review checks it.
- Not built:
  - writing the report to a file in the run directory;
  - asking workers for their stacks over the network;
  - unwinding from outside the process.
