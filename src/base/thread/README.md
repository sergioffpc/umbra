# thread

The `thread` module holds what each thread of umbra does first. Some state
belongs to one thread alone, so each thread has to set its own. Before any
other work, a thread sets three things:

- how it computes with numbers very close to zero;
- a second stack, on which a crash can still be reported when the thread's own
  stack is full;
- its name, which debuggers and `top -H` show.

The code of a thread that umbra starts makes one call for all three, before
anything else. The threads of oneTBB's pool are not started by umbra, so they
are set up as they enter an arena, a group of threads that works together. A
CPU device does it for its own arena, and this module for the main thread's.
The main thread sets the first two, and keeps the program's name.

The module depends on `core` and `quantity`. `machine`, `pipeline`, `cpu`,
`service`, `discovery`, `run` and `apps/umbra` call it on the threads they
start.

Public headers (`include/umbra/base/thread/`):

- `thread_setup.h`: what each thread does first, and how threads are named.
- `floating_point.h`: what floating-point and subnormal numbers are, and the
  mode that flushes subnormal numbers to zero: FTZ and DAZ on x86-64, FZ on
  arm64.
- `signal_stack.h`: each thread's alternate signal stack. The crash report
  of `apps/umbra` runs on it, so a stack overflow is reported too.
