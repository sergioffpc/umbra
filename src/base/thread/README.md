# thread

The `thread` module holds what each thread of umbra does first. A thread
sets its floating point mode, its alternate signal stack and its name
before any other work. That covers every thread umbra starts, and every
oneTBB pool thread that enters one of umbra's arenas.

The module depends on `core` and `quantity`. `machine`, `pipeline`, `cpu`,
`service`, `discovery`, `run` and `apps/umbra` call it on the threads they
start.

Public headers (`include/umbra/base/thread/`):

- `thread_setup.h`: what each thread does first. It sets the floating
  point mode, the alternate signal stack and the thread's name.
- `floating_point.h`: the floating point mode of each thread. It flushes
  subnormal numbers to zero: FTZ and DAZ on x86-64, FZ on arm64.
- `signal_stack.h`: each thread's alternate signal stack. The crash report
  of `apps/umbra` runs on it, so a stack overflow is reported too.
