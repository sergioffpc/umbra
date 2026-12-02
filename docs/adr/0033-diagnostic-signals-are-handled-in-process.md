# Diagnostic signals are handled in-process

Revised by docs/adr/0034-stack-reports-name-their-functions.md: each frame
of the report, and of the crash report, is written with the function it
lies in, which Abseil's symbolizer reads from the object's symbol table.

A running umbra shows where its threads are when it receives a signal, and
writes it on stderr: SIGUSR1 asks for the report and umbra carries on;
SIGQUIT (Ctrl+\ in the terminal) asks for the same report and then ends
umbra. Before this, seeing where a render that seems stuck is working took
a debugger attached from outside (`lldb -p`), and every thread was named
`umbra`. The handler is installed in `main`, beside the crash report of
the fatal signals, so that it covers every command
(`apps/umbra/thread_stacks.h`).

## The two signals

- **SIGUSR1 reports and carries on.** It suits a process without a
  terminal, a worker or a container, which `pkill -USR1 -x umbra` reaches
  without its process ID. A SIGUSR1 that arrives while a report is being
  written is ignored.
- **SIGQUIT reports and dies of the signal**, as a Go program does: the
  default action is restored and the signal raised again, so umbra dumps
  core and the shell's exit status is 131. Ctrl+\ reaches the umbra in the
  foreground without its process ID, and stays the way to end a umbra that
  no longer answers Ctrl+C, now with the stacks of where it hung. A SIGQUIT
  that arrives during a report ends the process once that report is done.
- A crash during a report wins: the crash report handles it as usual.

The report holds the version, build and CPU, the process ID, the time,
and every thread by its ID, its name and its stack, then the build IDs of
the objects the frames lie in, as the crash report writes them, so that
the same symbolizing command reads both (CONTRIBUTING.md). It holds no run
state: no phase, frame or progress.

## Every thread walks its own stack

A thread can unwind only its own stack. The thread that receives the
signal asks each other thread, listed from `/proc/self/task`, with a signal
sent to that thread alone (`rt_tgsigqueueinfo`); each walks its stack into
a slot of its own, and the first thread writes all of them once they have
answered or three seconds have passed, listing a thread that has not as
`no answer`. No lock is taken and only the first thread writes, so the
output never interleaves. Everything runs in signal handlers, with
async-signal-safe calls only, but `dladdr`, as in the crash report.

The walk starts from the registers the signal interrupted, not from the
handler: stepping through the kernel's sigreturn trampoline lets LLVM's
libunwind apply the call frame information of the instruction before the
interrupted one, and on arm64 authenticate a signed return address with
the wrong modifier, which faults on a CPU with FEAT_FPAC. The crash report
walks the same way.

## Thread names

umbra names each thread it starts after what it does (`accept`,
`progress`, `device-0`), through `core::ConfigureThread(name)`, which every
thread calls first, and oneTBB's workers `tbb-worker-<n>`, through a
`tbb::task_scheduler_observer` of the main thread's implicit arena and of
each CPU device's. A worker that only ever serves the implicit arena of
another thread, or a library's own arena, keeps the name `umbra`. The main thread keeps the program's name, which is the process's
and the one `pkill -x umbra` matches. `top -H`, a debugger and the report
show the names.

## Interrupted system calls

The handler is installed with `SA_RESTART`, but `poll`, `epoll_wait`,
`select`, `nanosleep` and socket calls with a timeout return `EINTR`
regardless. Every blocking call umbra makes itself retries on `EINTR`
instead of failing, so that asking for the stacks never breaks a
connection or a render (CONTRIBUTING.md, "Interrupted system calls").

## Considered options

- **ptrace from a helper process.** A thread cannot ptrace its own
  process, so a helper would be needed; LLVM's libunwind unwinds only the
  local process, so remote unwinding would need a new dependency
  (libunwind-ptrace or elfutils' libdw); and it would add nothing over
  `lldb -p`.
- **SIGQUIT with its default action only.** Ctrl+\ would end a hung umbra
  without telling where it hung.
- **Periodic sampling.** It is `perf`'s job; the report is one snapshot
  per signal.

## Consequences

- SIGUSR1 and SIGQUIT are umbra's own: a library that installs a handler
  on either would replace the report.
- A signal that arrives before `main` installs the handler, in the first
  milliseconds of a process, still has its default action: SIGUSR1 ends
  umbra.
- Code that blocks SIGUSR1 in a thread leaves that thread `no answer`.
- Each new blocking call must retry `EINTR`, which review checks.
- Not built: writing the report to a file in the run directory, asking
  workers for their stacks over the network, and unwinding from outside
  the process.
