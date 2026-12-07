# A run ends with hints, each drawn from what it measured

Revised by docs/adr/0035-only-the-render-node-renders.md: a worker is a
render node, and its hints are built otherwise than the section on a
worker's machine below says. A render node evaluates no rule: it sends its
raw figures of each frame (`kFigures`), and the coordinator evaluates the
rules on them and names the render node in the hints they fire
(docs/architecture.md, *Figures*).

This decision extends docs/adr/0023-phases-are-timed-and-reported.md, which
measures each phase of a render and reports its time and sizes, with
advice: when those figures show that a render waited on something outside
umbra, such as the disk, the network, the memory or the CPU limits of a
container, umbra says what held it back and which setting of the system
would lift it. ADR 0023's figures tell a user where the time went; they do
not tell a user who does not know the kernel's knobs which one to turn.

## A hint is a finding with its evidence and its remedy

A hint names three things:

- **What was measured**: the figures of the run that show the problem, with
  their values, such as the share of the commit a data connection spent
  blocked, and the rate it reached.
- **What explains it**: the state of the system that the figures point at,
  read from the system itself, such as the receive buffer the kernel
  granted against the one umbra asked for.
- **The remedy**: the setting to change, as a command the user can run:
  a `sysctl`, a `podman run` or `docker run` option, a mount option.

```
hint: data connection to render02 ran at 380 MiB/s, blocked 54% of the commit;
      umbra asked for an 8 MiB receive buffer and the kernel granted 208 KiB.
      Raise the limit to the bandwidth-delay product of the link:
      sysctl -w net.core.rmem_max=<bytes> net.core.wmem_max=<bytes>
      <bytes> = link speed (ethtool <interface> | grep Speed) / 8
                x round trip (ping -c 10 render02, avg)
hint: 18400 major page faults during render stalled it 2.1 s; the
      container's memory limit, 16 GiB, was reached 37 times, against a peak
      RSS of 15.8 GiB.  podman run --memory=24g ...
```

## A value when umbra can derive it, a command when it cannot

The remedy gives a value only when the value follows from what umbra
measured, or is one umbra itself asked the system for and was refused: a
memory limit from the peak RSS, a CPU limit from the devices the run used,
the socket buffer umbra asked for when the kernel's ceiling, which the hint
shows beside it, is lower. When the right value depends on what umbra cannot
measure,
such as the speed of a link, the round trip of a network umbra only
sampled, or the throughput a disk can sustain, the hint gives the commands
that measure it (`ethtool`, `ping`, `iostat -x`) and the formula that turns
their output into the value. A value umbra guessed would look as
authoritative as one it derived, and a user would apply it.

## A hint needs two figures that agree

A rule fires only when a figure of the run and a figure of the system agree
on the cause: a slow connection alone is no hint, a slow connection whose
buffer the kernel capped is. Rules that compare two figures of the same run
(the buffer asked for and the one granted, the peak RSS and the memory
limit) are preferred over rules with an absolute threshold, which would
fire differently on every machine. Where a threshold is unavoidable, it is
a constant of umbra's, chosen to stay quiet on a healthy machine, and the
README documents every rule with its threshold. A hint that sends a user
after the wrong setting costs more than a missing one.

The figures come from what ADR 0023 measures and from the system, read
once per phase or once per run, never on the render's hot path
(docs/adr/0003-no-allocations-on-the-hot-path.md):

- the process's resource usage (`getrusage`): page faults, major and minor,
  and involuntary context switches;
- the pressure stall information of the kernel (`/proc/pressure/io`,
  `memory`, `cpu`);
- the limits and counters of the process's cgroup (`memory.max`,
  `memory.events`, `cpu.max`, `cpu.stat`), which say whether a container
  holds umbra back;
- for each connection of a distributed render
  (docs/adr/0022-remote-devices-are-reached-over-tcp.md), the kernel's
  `TCP_INFO` (round trip, retransmissions) and the buffer sizes it granted;
- the file system of the files umbra reads and writes (`statfs`), which says
  whether they are on a network mount.

umbra runs on Linux only, so the rules read Linux's interfaces only.

## umbra advises and never changes the system

umbra never changes a setting of the system, and never runs the commands it
suggests. Most of them need root, and they change the machine for every
other process on it; the user decides.

## Where the hints go

At the end of the run, after the run's summary, umbra writes each hint once
at the info level of docs/adr/0002-cli-diagnostics-on-stderr.md, its text
starting with `hint:` so that a script can find it; `-q` hides them, as it
hides every info line. Each line of the report of ADR 0023 carries, under
`hints`, the hints that the frame's figures fired, each with the name of
its rule, the figures it read and the remedy, so that a script comparing
runs sees when a hint appears or goes away. Adding the field keeps the
report's schema version.

A worker reads its own machine: its cgroup, its kernel's limits, its side
of each connection. It sends its hints with the figures of its render
product, and the coordinator writes them naming the worker. A worker's
hints are decided and not built: no message carries a hint, and a worker
evaluates no rule. The coordinator evaluates the network rules from its own
side of each worker's connections, its kernel's buffers and `TCP_INFO`, and
names the worker in the hints they fire.

## Considered options

- **umbra tunes the system itself.** Rejected: it would need root, would
  change a machine shared with other processes, and would hide from the user
  why the next render, run without umbra's changes, is slower.
- **A separate command, `umbra doctor`, that inspects the machine.**
  Rejected: without a run's figures it can only list settings that might
  matter, and a user cannot tell which of them held a given render back. The
  hints are worth giving because they come from the run they explain.
- **A checklist of settings in the README, with no rules.** Rejected for the
  same reason: it tells every user about every setting. The README still
  documents each rule, so a user can read why a hint fired.
