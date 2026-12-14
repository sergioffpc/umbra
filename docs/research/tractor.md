# Pixar Tractor 2

A survey of what Pixar's render farm manager **Tractor** does, from the job
it is given to the commands its blades launch, written for the design of a
farm manager that will run `umbra render` as its jobs. It describes Tractor
2.4, the latest release its documentation names, as of 2026-12-06. It
describes Tractor and maps it onto umbra's existing contract; it recommends
no design.

**Sources.** Primary sources only. No secondary source was needed:

- The Tractor 2 documentation space on `rmanwiki-27.pixar.com`
  ([Tractor 2][t-home]), where `rmanwiki.pixar.com` now redirects. Every
  page of the space was read in its Markdown form (`/space/TRA/<id>.md`);
  each claim below links the page that owns it.
- The Tractor [Release Notes][t-rn] and [Tractor 2 Features][t-feat] pages
  in that space. The newest entry is *Changes in 2.4 2091325*. The release
  notes give build numbers but no dates, so when 2.4 shipped is not
  documented.
- Pixar's [Tractor product page][t-product], for the current version and
  licensing only.

Some pages still describe the 2.0 packaging and disagree with newer ones;
where they do, both are given and the disagreement is named. "Not
documented" means no page of the space says it, not that Tractor lacks it.

## Contents

- [1. Architecture](#1-architecture)
- [2. Job model](#2-job-model)
- [3. Scheduling](#3-scheduling)
- [4. Failure handling](#4-failure-handling)
- [5. Progress and output](#5-progress-and-output)
- [6. Job lifecycle at a glance](#6-job-lifecycle-at-a-glance)
- [7. Interfaces](#7-interfaces)
- [8. Operations](#8-operations)
- [9. Relevance to umbra](#9-relevance-to-umbra)
- [10. What the sources leave open](#10-what-the-sources-leave-open)

## 1. Architecture

**Components.** Tractor is a central job queue, the *engine*, and an
execution server on each farm host, the *blade*, with a web *Dashboard*,
command-line and Python tools, and components that talk to each other over
HTTP and JSON ([About Tractor][t-about]):

- **tractor-engine** is a multi-threaded C++ process that answers HTTP
  requests and keeps the database of spooled jobs
  ([Implementation][t-impl]); it is installed on one host only, on Linux or
  macOS ([System Requirements][t-sysreq]). It also serves the Dashboard's
  web content and collects the blades' status ([tractor-engine][t-engcli]).
- **tractor-blade** is a pure Python execution server, for Linux, macOS and
  Windows, with Python 2.7 or 3.6+ ([System Requirements][t-sysreq]). It
  tracks the host's health, decides when it has capacity, *fetches* a task
  from the engine and launches its commands, and reports their status
  ([tractor-blade][t-blade]). The blade makes outbound requests only for
  work; its own port (9005/tcp) is needed to interrupt a running job and for
  some status reports ([Configuration][t-config]).
- **The Dashboard** is a JavaScript application served by the engine
  ([Implementation][t-impl]).
- **tractor-spool** sends job files into the queue, or builds a one-task
  job from a command line ([tractor-spool][t-spool]).
- **tq** and the Python query and author APIs (§7).
- **The job database** is PostgreSQL, which the engine starts, stops,
  creates and upgrades as a subprocess; only the engine connects to it, by
  default on the loopback interface ([Implementation][t-impl],
  [PostgreSQL][t-pg]). Scripts are told to go through the engine's
  protocols, not the database, whose schema changes between releases
  ([Implementation][t-impl]). The Implementation page names PostgreSQL 9.3
  and Python 2.7.1 as bundled; it describes the 2.0 packaging, and the
  System Requirements page, which names Python 3.6+, is newer.
- **nimby**, a small desktop application to control whether a workstation's
  blade takes farm work (§8).

**Ports.** The engine listens on 80/tcp for everything, and on 80/udp for
progress updates from blades; the default command-log server listens on
9180/tcp; PostgreSQL on 9876/tcp, loopback only; blades on 9005/tcp; an
optional SSDP discovery on 239.255.255.250:1900/udp
([Configuration][t-config]). Clients find the engine by `--engine`, the
`TRACTOR_ENGINE` variable, the DNS name `tractor-engine`, or that multicast
discovery when the name does not resolve ([tractor-blade][t-blade],
[Engine][t-engine]).

**Configuration.** Policy lives in JSON files: `tractor.config` (engine and
scheduling), `blade.config` (blade profiles), `crews.config` (users and
permissions), `limits.config` (limits and shares), `db.config` (database),
and `menus.config` (Dashboard menu items). A site directory given by
`--configdir` holds only the files it changes; for `tractor.config` and
`db.config` it may hold only the changed keys, overlaid on the stock file
([Configuration][t-config], [Custom Menu Items][t-menus]). Files can include
others with `@merge('file')` ([Configuration][t-config]). A
`/Tractor/ctrl?q=reconfigure` request reloads blade, crews and limits
configuration at run time ([Tractor URL API][t-url]).

**How blades are matched to work.** Three things decide which blade may run
a command:

- **Blade profiles.** Each blade introspects its host names and addresses,
  CPU count, GPUs, memory, disk and platform, fetches `blade.config` from
  the engine, and takes the *first* profile in `BladeProfiles` whose `Hosts`
  tests it passes (glob patterns on name and platform, `MinNCPU`,
  `MinPhysRAM`, `MinNGPU`, `GPU.label`, `PathExists`); `ProfileDefaults`
  supplies every key a profile does not set ([Server Profiles][t-profiles]).
- **Access.** A profile's `Access.Crews` says which users' jobs may use its
  blades. The engine computes, when a job becomes active, which profiles may
  run it, and filters on that map when a blade asks for work
  ([Server Profiles][t-profiles]).
- **Service keys.** A profile's `Provides` lists abstract, site-chosen,
  case-insensitive keywords; a command's `-service` expression must match
  them. Every blade also provides its host name, its IP address and its
  profile name ([Job Scripting][t-script]). Expressions combine keys with
  `&&` (or a comma), `||`, `!`, parentheses and quoted glob patterns, and
  test blade metrics: `@.disk` and `@.mem` (free GB), `@.nCPUs`, `@.cpu`
  (load normalized by CPUs), `@.sa` (free slots) ([Job Scripting][t-script]).
  Release 2.2 added a key for installed, not free, RAM ([Release
  Notes][t-rn]). Annotations in `Provides` make a key counted per blade
  (`Key(max:2)`), advertised only once another key is used up
  (`Key(after:Other)`), or mandatory, so that only commands asking for it
  match the blade (`Key(R)`) ([Advanced Blade Capability
  Advertisement][t-adv]).

**Capacity.** A profile's `Capacity` sets when a blade stops asking for
work: `MaxSlots` (concurrent commands; 0 means one per CPU), `MaxLoad`
(normalized load average), `MinRAM` and `MinDisk` (free GB, optionally on a
named disk). `UDI`, a site-defined *desirability*, makes some blades get
work first, but only when blades are idle ([Server Profiles][t-profiles]).
The page's own example sets `MaxSlots` to 1 while its text calls 0 the
default. `TaskBidTuning: "immediate"` makes a blade ask again as soon as a
command exits ([Server Profiles][t-profiles]).

## 2. Job model

A **job** is a tree of **tasks**; a task holds a list of **commands**; each
launch of a command is an **invocation**, recorded with its blade, times,
PID, exit code and resource use; a **blade** runs commands
([Glossary][t-glossary]).

**Formats.** A job is usually an *alfscript*, a Tcl script of the operators
`Job`, `Task`, `RemoteCmd`, `Cmd`, `Instance`, `Iterate` and the deprecated
`Assign`, compatible with Pixar's earlier Alfred
([Job Scripting][t-script], [Job Scripting Operators][t-ops]). A JSON format
(`"TractorJob": "2.0"`) describes the same tree ([JSON Job
Scripting][t-json]), and the Python `tractor.api.author` module builds
`Job`, `Task`, `Command` and `Instance` objects and spools them (§7).
`tractor-spool` parses the file on the client before sending it, and
`--parse-debug` only checks it ([Implementation][t-impl],
[tractor-spool][t-spool]).

**Dependencies.** A task's `-subtasks` are its prerequisites: a task runs
its own commands only once every subtask has completed successfully, and
sibling subtrees run in parallel ([Job Scripting][t-script]).
`-serialsubtasks 1` chains a task's immediate children instead, each
waiting for the previous sibling's whole subtree ([Job Scripting
Operators][t-ops]). An `Instance {title}` in a subtask list points at a task
elsewhere in the tree, a shared prerequisite such as an environment map
several frames need ([Job Scripting Operators][t-ops]). A task's commands
run in sequence ([Job Scripting][t-script]). Between jobs, `-afterjids`
waits for other jobs to complete and `-after {month day hh:mm}` for a time
([Job Scripting Operators][t-ops]).

**Commands.**

- **`RemoteCmd`** launches a program on a blade that matches its
  `-service`. The launch expression is tokenized as a Tcl list and passed to
  `execvp`, with no shell: pipelines and wildcards need an explicit shell
  ([Job Scripting][t-script], [Job Scripting Operators][t-ops]).
- **`Cmd`**, a *local* command, runs on the host that spooled the job,
  which must itself run a blade. With `-atleast`/`-atmost` and `-service` it
  can also bind several remote blades and pass their names to a client such
  as `netrender` through `%h`/`%H` ([Job Scripting][t-script],
  [Job Scripting Operators][t-ops]).
- **`-id` and `-refersto`** run a command on the same blade as an earlier
  one; a `-service` on a *Task* checks a blade out for the whole task, freed
  when the last command referring to it ends ([Job Scripting][t-script]).
- **`-msg`** pipes text to the command's stdin ([Job Scripting
  Operators][t-ops]).

**Substitutions** at launch: `%j`, `%t`, `%c` (job, task, command ids),
`%h`/`%H` (bound host names), `%n` (bound slots), `%r` (recover mode),
`%R` (resume loop count), `%q` (quality hint), `%D(path)` (directory
mapping), and `~`. The blade also sets `TR_ENV_JID`, `TR_ENV_TID`,
`TR_ENV_CID`, `TR_ENV_JOB_PROJECT` and `TR_ENV_TRACTOR_ROOT` in each
command's environment ([Job Scripting][t-script]).

**Dynamic jobs.**

- **`Iterate`** replicates a `-template` block for a variable from `-from`
  to `-to` `-by` a step, or in a "binary" order that renders frames in
  progressive detail ([Job Scripting Operators][t-ops]).
- **`-expand 1`** on a command makes its stdout, or a named file, new task
  descriptions grafted under its task when it exits. Since 2.1 a running
  command can print `TR_EXPAND_CHUNK "file"` to add tasks that run alongside
  it, as a simulation feeding renders ([Job Scripting Operators][t-ops],
  [Release Notes][t-rn]).
- `tractor-spool --range`, `--itervalues` and `--iterfile` build a job of one
  task per value from a command template ([tractor-spool][t-spool]).

**Cleanup and postscript.**

- A task's `-cleanup` commands run after its `-cmds`, or when the job is
  deleted if the task was on an active path, or on a task restart if a
  shared server was checked out ([Job Scripting Operators][t-ops]).
- `Job -cleanup` runs commands "on job termination" ([Job Scripting
  Operators][t-ops]).
- `Job -postscript` runs commands after the job: `-when done` after every
  task succeeded, `-when error` once the job has stalled with every remaining
  task blocked by errors, `-when always` in both cases. Alfred's `-whendone`
  and `-whenerror` become local postscript commands
  ([Job Scripting Operators][t-ops]).
- `-chaser` and `-preview` give a command the Dashboard can launch to view
  a task's output, after or before the task completes
  ([Job Scripting Operators][t-ops]).

**Attributes.** Command attributes set on a job or task are inherited:
`service`, `tags`, `maxslots` and `envkey` set on a command override the
task's, which override the job's ([Glossary][t-glossary]). The job-level
`-service` and `-tags` are combined with each command's: the service by
AND, the tags by union ([Job Scripting Operators][t-ops]).

| Attribute | On | What it does | Source |
|---|---|---|---|
| `-priority` | Job | A float; larger is considered first; ties go by the scheduling mode, usually spool order. | [ops][t-ops] |
| `-tier` | Job | The dispatching tier (§3). | [ops][t-ops] |
| `-service` | Job, Task, RemoteCmd | Service key expression (§1); on a Job, ANDed with each command's. | [ops][t-ops] |
| `-avoid` | Job | Keys or hosts to exclude, appended as AND NOT. | [ops][t-ops] |
| `-tags` | Job, RemoteCmd | Limit tags counted against `limits.config` (§3). | [ops][t-ops] |
| `-projects` | Job | Affiliations matched to limit shares (§3). | [ops][t-ops] |
| `-crews` | Job | Restricts the job to a subset of the owner's crews. | [ops][t-ops] |
| `-maxactive` | Job | Cap on the job's concurrently active commands. | [ops][t-ops], [limits][t-limits] |
| `-atleast`, `-atmost` | Job, RemoteCmd | The slots a command needs and may take on one blade; `-samehost` keeps them on one host. | [ops][t-ops] |
| `-envkey` | Job, RemoteCmd | Names the environment handlers the blade applies (§8); `{setenv A=b}` sets variables. | [ops][t-ops] |
| `-retryrc` | RemoteCmd | Exit codes after which the command is reset to Ready (§4). | [ops][t-ops] |
| `-minrunsecs`, `-maxrunsecs` | RemoteCmd | Accepted elapsed time; a command outside it is an error, and one past the maximum is killed. | [ops][t-ops] |
| `-resumeblock`, `-resumewhile`, `-resumepin` | Task, RemoteCmd | Checkpoint and resume loops (§4). | [ops][t-ops], [chk][t-chk] |
| `-expand` | RemoteCmd | The command writes new tasks. | [ops][t-ops] |
| `-metadata` | Job, Task, Command | A site string Tractor ignores, searchable in tq and Dashboard filters; task and command metadata since 2.1. | [ops][t-ops], [rn][t-rn] |
| `-comment` | Job | Free text, usually the generator's version and context. | [ops][t-ops] |
| `-editpolicy` | Job | The `crews.config` edit policy that applies (§3). | [ops][t-ops] |
| `-dirmaps` | Job | Path mappings by zone (§8). | [ops][t-ops], [dirmap][t-dirmap] |
| `-etalevel` | Job | The tree level used for the time-to-completion estimate; the glossary calls it unused. | [ops][t-ops], [glossary][t-glossary] |

A task is `blocked`, `ready`, `active`, `error` or `done`
([Glossary][t-glossary]). A job is paused, delayed or waiting on other jobs
separately from its tasks' states ([Idle Job or Task][t-idle]).

## 3. Scheduling

**Order.** Jobs are grouped first by **dispatching tier**: every job in a
higher tier is considered before any in a lower one. Tiers are defined in
`tractor.config`, jobs go to `default` unless spooled with `--tier`, and an
administrator can move a job between tiers or pause a whole tier
([Scheduling Modes][t-sched]). The Engine page gives the default tiers as
`admin` 111, `rush` 99, `default` 50 and `batch` 10; the Scheduling Modes
page's example uses other values ([Engine][t-engine],
[Scheduling Modes][t-sched]). Within a tier, jobs are sorted by priority,
then by the tier's **scheduling mode** ([Scheduling Modes][t-sched]):

- **P+FIFO**, the default: the earliest-spooled job of the highest priority
  takes every blade it can use, then the next job.
- **P+RR**: round-robin among jobs of equal priority; it favors jobs with
  long tasks, and the page says it is rarely used in production.
- **P+ATCL**, *active task count leveling*: the job with the fewest active
  tasks gets the next blade; favors older jobs.
- **P+ATCL+RR**: as ATCL, with a round-robin that spreads blades over time
  across all jobs of a priority; favors the jobs that have waited longest
  for a blade.
- **P+CHKPT**: for checkpointing jobs (§4): FIFO, but each job is held once
  every active task has reached a checkpoint, and the top job resumes when
  every job of its priority has.

Every mode but P+FIFO costs the engine more per assignment
([Engine][t-engine]). A user may also *shuffle* one of their own jobs ahead
of their earlier jobs of the same priority without changing anyone else's
order ([Job List Pane][t-joblist], [Release Notes][t-rn]).

**Limits.** `limits.config` defines counters keyed by tag. A command's tags
are its own `-tags`, the job's, and its program's name; each launch
increments them and each exit decrements them, and a command waits while a
counter is at its maximum ([Limits Configuration][t-limits]). Each limit has:

- `SiteMax`, over the farm, counted per launch or, with
  `SiteMaxCounting: "perHost"`, once per host;
- `OwnerMax` per job owner, with `OwnerExceptions`;
- `BladeMax` per blade, with `BladeExceptions`;
- `JobMax` per job;
- `TaggedBlades`, which counts every assignment to the named profiles or
  hosts, whatever the job.

`-1` means unlimited ([Limits Configuration][t-limits]). The usual use is
license seats ([Job Scripting Operators][t-ops]). Current tallies are
queried with `/Tractor/queue?q=limits` ([Tractor URL API][t-url]).

**Shares.** A limit with a `Shares` dictionary attributes its count to the
job's projects (`-projects`; unaffiliated jobs are `default`), each with a
`nominal` fraction it may use, a `cap` it may grow to while other shares are
idle, and a `reserve` kept idle for it. Fractions are rescaled to sum to 1,
and what is left goes to `default` ([Limits Configuration][t-limits]). This
is what Tractor calls *Adaptive Farm Allocations*, as in 60% of the farm to
one film and 30% to another ([Release Notes][t-rn]).

**Fair share.** Tractor's fairness is the ATCL modes, which level active
task counts across jobs of equal priority, and the shares above, which
level by project. No page describes a fair share that weighs past usage or
decays it over time.

**Preemption.** No page describes a scheduler that stops running tasks to
make room for a higher-priority job. When every blade is busy, a task goes
to whichever blade frees next ([Server Profiles][t-profiles]). Running
tasks are stopped by people and rules: a retry, an interrupt, an eject, a
NIMBY eject, a `-maxrunsecs` bound (§4, §8), or, cooperatively, the yields
of P+CHKPT.

**Crews and permissions.** A crew is a named list of users, which may
include other crews and exclude members with a leading `-`. Four names are
reserved: `ValidLogins` (who may log in; `@syslogins` admits every account
the engine host resolves, `@externlogins` defers to a site script),
`BannedLogins`, `Wranglers` (may change other users' jobs) and
`Administrators` (may change site policy) ([Crews][t-crews]). Crews gate:

- who may use a blade profile, through `Access.Crews`
  ([Server Profiles][t-profiles]);
- who may change which job attribute, through `JobEditAccessPolicies` keyed
  by attribute (`priority`, `tier`, `pause`, `retry`, `skip`, `delete`,
  `runsecsbounds`, `slotbounds`, and others), where `@owner` grants a job's
  owner and a job picks its policy with `-editpolicy`
  ([Crews][t-crews]).

Passwords are checked on the engine host, through PAM or a site script, or
not at all ([Crews][t-crews], [Login Management][t-login]).

**Pausing.** A job can be paused: it gets no new dispatches, and its
running tasks continue ([Tractor URL API][t-url], [Job List
Pane][t-joblist]). `tractor-spool --paused` spools a job paused, "until its
priority is later changed from a negative to a positive number"
([tractor-spool][t-spool]). Each tier can be paused, all dispatching can be
paused from the Dashboard's admin tab, and an engine started with `--paused`
dispatches nothing until it is resumed ([Scheduling Modes][t-sched],
[Admin][t-admin], [tractor-engine][t-engcli]).

**Slots.** A blade has `MaxSlots` abstract slots, which a site makes stand
for CPUs, memory or both; a command takes between its `-atleast` and
`-atmost` free slots, and `%n` tells it how many it got
([Job Scripting Operators][t-ops]). Counted service keys bound how many
commands of one kind share a blade ([Advanced Blade Capability
Advertisement][t-adv]).

**Why a job does not run.** The engine's *tracer* reports, for the next
assignment pass or for a named blade or job, why each job was or was not
picked; the Dashboard's *Trace Job* shows it ([Idle Job or Task][t-idle],
[Tractor URL API][t-url]).

## 4. Failure handling

**Exit status.** A command that exits 0 succeeds; any other status puts its
task in error, and every task that depends on it waits, while independent
tasks go on ([Job Scripting][t-script]). A command killed by a signal is
reported with the negative signal number, as `-15` for SIGTERM
([Job Scripting][t-script]). A command can override its own exit status by
printing `TR_EXIT_STATUS nnn` (or `ALF_EXIT_STATUS nnn`): the value decides
success or failure instead of the process's status, which lets a wrapper
fail a job when a library errs and the program still exits 0, or the
reverse ([Job Scripting][t-script]). The pages disagree on what follows the
directive:

- The Job Scripting page says the blade starts shutting the process group
  down if the program has not exited within two seconds, unless the
  profile sets `"TR_EXIT_STATUS_termination": 0`.
- Release 2.1 made the default to wait for the program's own exit, with
  `"TR_EXIT_STATUS_terminate": 1` restoring the kill, and the Server
  Profiles page documents `TR_EXIT_STATUS_terminate` that way
  ([Release Notes][t-rn], [Server Profiles][t-profiles]).

**Retries.**

- **`-retryrc {codes}`** on a command: an exit with one of the codes resets
  the command to Ready, to run on the next matching blade, for transient
  failures. `CmdRetryrcRetryAttempts` in `tractor.config` sets how many
  times, default 1 ([Job Scripting Operators][t-ops], [Engine][t-engine]).
- **`CmdAutoRetryAttempts`**: automatic retries for any other non-zero
  exit; default 0, off ([Engine][t-engine]).
- **`CmdAutoRetryStopCodes`**: exit codes never auto-retried unless the
  command's `-retryrc` lists them. The default is `[-9, -15, 10110,
  10111]`: SIGKILL, SIGTERM and the two codes Tractor gives a command whose
  elapsed time fell outside `-minrunsecs`/`-maxrunsecs` ([Release
  Notes][t-rn]). Which of the two codes is which is not documented. The
  Engine page says exits by SIGINT, SIGTERM or SIGKILL are not retried,
  "almost always due to deliberate external actions"; the Job Scripting page
  lists -2, -15 and -9; the default list above has no -2
  ([Engine][t-engine], [Job Scripting][t-script]).
- **Manual retry.** A user or wrangler retries a task, the error tasks of a
  job, or the active tasks of a job or a blade, which stops and requeues
  them; *skip* marks a task done so its parent can proceed; *restart*
  reruns the whole job as if freshly spooled, resetting manual edits
  ([Job List Pane][t-joblist], [Tractor URL API][t-url]).
- **History.** Each launch attempt is its own invocation record, so a
  task's retries can be listed (`tq invocations "jid=52 and iid > 1"`);
  `retrycount` counts a task's passes ([tq Cookbook][t-cookbook],
  [Glossary][t-glossary]).
- **Blade error throttle.** `RecentErrorThrottle: [5, 30, 120]` stops a
  blade taking work for 120 s after 5 failed commands within 30 s; a third
  value of -1 puts it in NIMBY until an administrator clears it
  ([Server Profiles][t-profiles]).
- **Unresponsive blades.** Release 2.2 mentions "engine auto-retries of
  tasks on unresponsive blades" ([Release Notes][t-rn]). How long the engine
  waits before it declares a blade unresponsive is not documented; a
  blade's `heartbeattime` is the last time it contacted the engine
  ([Glossary][t-glossary]). The Dashboard marks a command the blade runs and
  the engine does not know as LOST, and one the engine believes running and
  the blade does not as PID "unknown" ([Blade Info Pane][t-bladeinfo]).

**Time limits.** `-maxrunsecs` kills a command that runs longer;
`-minrunsecs` marks one that ends sooner an error; both default to
unbounded ([Job Scripting Operators][t-ops]). `tractor-spool -T
[MIN,]MAX` sets them for a one-command job ([tractor-spool][t-spool]). The
signal used to kill at `-maxrunsecs` is not documented.

**Killing.** To interrupt a command, the blade on Linux and macOS sends
SIGINT, then SIGTERM, then SIGKILL, to the command's whole process tree.
`--killdelay=SECS` sets the time between steps, and `--no-sigint` starts at
SIGTERM ([tractor-blade][t-blade], [Release Notes][t-rn]). The default delay
is not documented. On Windows the blade calls `TerminateProcess` and
reports `-15` ([Engine][t-engine]). The kill comes from:

- *Interrupt Job*: pause the job and kill its active tasks;
- *Interrupt* a task: kill it and leave it in error, while others run on;
- *Retry Running Tasks* or an *eject*: kill and requeue;
- *Delete Job*;
- the `kill` operation of tq and the query API, which leaves the task in
  error

([Job List Pane][t-joblist], [Tractor URL API][t-url], [Release
Notes][t-rn]). A site's blade filter can also end a command when its output
matches a pattern (§5). How a kill-and-requeue differs on the wire from an
interrupt is not documented: both go through the same escalation.

**Checkpoint and resume.** Tractor has two schemes
([Checkpoint-Resume and Incremental Processing][t-chk]):

- **Retry from the last partial result.** `%r` in a command line expands
  to 0 on a first launch or a full restart, and to a positive integer when a
  user asks to resume from a checkpoint, for programs that take such a flag,
  as `prman -recover %r`. Tractor itself keeps no checkpoint; the program
  does.
- **Incremental checkpoint-resume loops.** A command with `-resumewhile`
  exits after a fixed amount of work and is relaunched until it reports it
  is complete. The condition is `{exitcode NNN}`, "resume while the exit
  code is NNN" (0 means complete, anything else an error), or
  `{testcheckpoint exr FILE}`, where the blade reads an OpenEXR image for
  "auxiliary data indicating that it is an incomplete checkpoint"; which
  data it reads is not documented. Every task from the command up to the
  enclosing `-resumeblock` task is rerun on each pass, as a retry would
  rerun them; `%R` gives the pass count and `%q` whether the inputs reached
  final quality. `-resumepin 1` keeps every pass on the first pass's blade;
  by default a pass may run on any matching blade
  ([Job Scripting Operators][t-ops]). The P+CHKPT mode (§3) schedules
  these loops across all the jobs of a tier.

Both schemes were written for RenderMan 19's checkpoint and incremental
rendering ([Checkpoint-Resume and Incremental Processing][t-chk]).

## 5. Progress and output

**Progress.** The blade scans each command's **stdout** for `TR_PROGRESS
nnn%` or `ALF_PROGRESS nnn%`, an integer from 0 to 100, and sends it to the
engine over UDP to draw the task's progress bar ([Job Scripting][t-script],
[Configuration][t-config]). It also recognizes RenderMan's own progress
messages, Katana's wrapping of them, and Nuke's `Frame 42 (7 of 9)`
([Task Graph Pane][t-graph], [Release Notes][t-rn]); the RenderMan format
is not spelled out in the pages. `--progresslimit` throttles the updates
([tractor-blade][t-blade]). The value is stored as the task's `progress`
([Glossary][t-glossary]).

**Directives in output.** Besides progress, a command's stdout carries
`TR_EXIT_STATUS nnn` (§4) and `TR_EXPAND_CHUNK "file"` (§2)
([Job Scripting][t-script], [Job Scripting Operators][t-ops]). A site's
`TractorSiteStatusFilter.FilterSubprocessOutputLine()` sees every output
line and may pass it, drop it, fail the task with a code, emit progress, or
start an expand; the documented example fails `prman` on warning `R10007`
([Site Status Filter][t-ssf], [Release Notes][t-rn]).

**Logs.** Everything a command writes to stdout and stderr goes to one log
file per task, never rotated ([Logging][t-logging]). The profile's
`CmdOutputLogging` sends it either to a Python log server the engine starts
(`logserver=host:9180`, the default) or straight to a shared file system
(`logfile=/share/%u/J%j/T%t.log`), which the page calls best practice for
large sites ([Logging][t-logging], [Server Profiles][t-profiles]). The
engine gives user interfaces a URL to fetch a task's log, built from
`SiteCmdLogRetrievalURL`, served by the engine or any web server
([Logging][t-logging], [Engine][t-engine]).

**Resource use.** The blade records each invocation's CPU, RSS and VSZ from
`rusage`, and its user, system and wall-clock times, into the database, on
Linux and macOS ([Tractor 2 Features][t-feat], [Glossary][t-glossary]). The
job record keeps elapsed and estimated total seconds
([Glossary][t-glossary]).

## 6. Job lifecycle at a glance

```
spool ──► (paused | after time | after jids) ──► tasks: blocked ─► ready ─► active ─┬─► done
                                                                     ▲             │
                                         retry, -retryrc, auto-retry,│             ├─► error ─► skip ─► done
                                         -resumewhile, eject ────────┘             │
                                                                                   └─ killed: interrupt (error),
                                                                                      retry or eject (ready)
all tasks done ──► postscript -when done ──► job done ──► archive or delete
stalled on errors ──► postscript -when error
```

Drawn from [Glossary][t-glossary], [Job Scripting Operators][t-ops],
[Job List Pane][t-joblist] and [Tractor URL API][t-url].

## 7. Interfaces

**Dashboard.** The web Dashboard lists jobs, shows each job's task graph
with progress bars, logs and preview buttons, lists blades and their
commands, and holds a tq query tab and administrative panes for engine
logs, metrics, limits, connections and dispatching ([Tractor UI
Tour][t-tour], [Job List Pane][t-joblist], [Task Graph Pane][t-graph]).
Jobs and blades take free-text *notes*; the engine adds a note when an
attribute changes, so a job's notes are its history; a wrangler can *lock*
a job against other users and *pin* it in their own list
([Release Notes][t-rn]). Sites add context-menu items in `menus.config`
that run central scripts on the selection; the documented example emails
wranglers for help ([Custom Menu Items][t-menus]).

**tq.** `tq` lists and operates on jobs, tasks, commands, invocations and
blades with a *search clause*, a boolean expression over attributes with
relative times (`spooltime < -1d`), affiliation prefixes (`Job.owner`),
column selection, sorting and limits ([tq][t-tq], [Search
Clauses][t-search]). Its operations include `pause`, `chpri`, `retry`,
`restart`, `delete`, `undelete`, `nimby`, `unnimby`, `kill` and
`reloadconfig`; each item is shown and confirmed unless `--yes`, and
`--archives` reaches deleted jobs ([tq][t-tq], [tq Cookbook][t-cookbook],
[Release Notes][t-rn]). The cookbook's *draining the farm* recipe nimbies
racks, polls their active tasks, and optionally retries them elsewhere
([tq Cookbook][t-cookbook]).

**Python APIs.**

- **`tractor.api.query`** offers the same lists and operations as tq,
  returning dictionaries, with `columns=`, `sortby=`, `limit=` and
  `archive=` ([Query Python API][t-query]).
- **`tractor.api.author`** builds `Job`, `Task`, `Command` and `Instance`
  objects, prints them as Tcl (`asTcl()`), and spools them (`spool()`,
  returning the job id, optionally blocking until processed); it also
  handles directory maps ([Job Author Python API][t-author]).
- Both connect lazily, configured by `TRACTOR_ENGINE`, `USER`,
  `TRACTOR_PASSWORD` or `setEngineClientParam()`, and can cache the session
  in a file ([Query Python API][t-query], [Job Author Python API][t-author]).
- Both install as wheels into a site's Python 2.7 or 3.6+ ([System
  Requirements][t-sysreq]).

**HTTP and JSON.** Every component talks to the engine over HTTP; most
replies are JSON ([Tractor URL API][t-url]). Edits need a session id
(`tsid`) from a login request. Documented requests include:

- queue control (`/Tractor/queue`): `jretry` (by error, active or task id),
  `jrestart`, `jinterrupt`, `tskip`, `jretire`, `jrestore`, `ejectall` for a
  blade, and `jattr`/`cattr` to set attributes such as priority, service or
  pause;
- queries (`/Tractor/monitor`): `jobs`, `jtree`, `taskdetails`, `tasklogs`,
  `blades`, `bdetails`, `statistics`, `statslog`;
- administration (`/Tractor/ctrl`): `reconfigure`, `status`, `tracer`,
  `loglevel`, `dbreconnect`, and NIMBY changes through the engine or directly
  on a blade (`/blade/ctrl?nimby=`).

([Tractor URL API][t-url]). The engine's health statistics (load,
assignments, running commands, backlogs, slots in use, queue lengths,
database commit backlog) come as JSON for a site's monitoring
([Tractor URL API][t-url], [Release Notes][t-rn]).

**Events and callbacks.** The Dashboard receives live job updates by
polling a subscription (`q=subscribe`) whose messages queue in a per-session
*mailbox* ([Tractor URL API][t-url], [Connections][t-connections]); the
pages mention this request but do not document its protocol for other
clients. No webhook or outbound event hook on the engine is documented.
The documented callbacks are on the blade: `TractorSiteStatusFilter` methods
called on each command's launch, launch failure, end and output line, and
on each request for work, which can add health tests such as a reachable
license server ([Site Status Filter][t-ssf]).

**Email.** `SiteSMTPServer` and `SiteDefaultMailDomain` let the engine mail
administrators "important messages" or complete an account creation
([Engine][t-engine]). No per-job notification on completion or failure is
documented; the documented ways to send mail are a command in the job, as a
`-postscript` or `Cmd ... Mail`, and a custom menu item
([Job Scripting][t-script], [Job Scripting Operators][t-ops],
[Custom Menu Items][t-menus]).

## 8. Operations

**Blade health and NIMBY.** A blade stops asking for work when its load,
free memory or free disk crosses its profile's `Capacity`
([Server Profiles][t-profiles]), and when its error throttle trips (§4). A
site's status filter can add its own readiness tests
([Site Status Filter][t-ssf]). *NIMBY* restricts which jobs a blade takes:
`1` only jobs spooled from its own host, a user name only that user's, `0`
anyone. It is set in the profile, on the command line, through the engine,
from the Dashboard or tq, or by the desktop `nimby` application, which can
also open a workstation to farm work only during its screen saver or after
5 minutes idle on Linux. Changing the mode lets running commands finish;
*Eject Active Jobs* kills and requeues them ([NIMBY][t-nimby]). Who may
change it is set by the profile's `NimbyCrews` and `NimbyConnectPolicy`
([Server Profiles][t-profiles]).

**Environment.** By default a command inherits the blade's environment.
The profile's `EnvKeys` list matches a command's envkeys by glob and applies
an `environment` dictionary, then a Python *environment handler*. The
`default` handler always runs first; others cascade per matching key; a
handler can also rewrite the command line. Tractor ships handlers for
RenderMan and Maya versions, and sites add their own from
`SiteModulesPath` ([Blade Environment Configuration][t-env], [Creating a
custom Environment Handler][t-envh], [Server Profiles][t-profiles]). The
blade can log each command's environment and command line (`--logenv`)
([tractor-blade][t-blade]). *Directory maps* rewrite paths per *zone*, such
as UNC on Windows and NFS on Linux, through `Job -dirmaps` and `%D(path)`
([Directory Mapping][t-dirmap]).

**Blade updates.** `VersionPin` in a profile names a blade module version;
on reload, blades running another version download it from the engine and
restart themselves ([Server Profiles][t-profiles]). `--supersede` on a blade
or the engine takes over from a running one, which first *drains*: it stops
taking or assigning work and exits once its launched tasks complete
([tractor-blade][t-blade], [tractor-engine][t-engcli]).

**Cleanup and archiving.** Task and job cleanup commands (§2) are the
documented means of deleting a job's files. Command logs are named by owner,
job and task so they can be cleaned up ([Logging][t-logging]); no automatic
log expiry is documented. With `DBArchiving`, a deleted job moves to
archive partitions of the database, where tq and the Dashboard can still
search it and from which it can be restored; without it, deletion removes
it ([PostgreSQL][t-pg], [Release Notes][t-rn]). Restoring an archived job
may fail if its cleanup commands already removed its files ([Release
Notes][t-rn]). `tractor-dbctl` backs up, restores, vacuums and purges the
database ([tractor-dbctl][t-dbctl]).

**Engine restart.** On start the engine reloads unfinished jobs from the
database and resumes dispatching them; commands marked active are
reconciled with the blades still running them ([Engine][t-engine],
[tractor-engine][t-engcli]). Invocation records keep the limit tags in
use, to rebuild limit counts after a restart ([Glossary][t-glossary]).

**Multiple engines.** The engine runs on one host ([System
Requirements][t-sysreq]). Clients pick an engine by `--engine` or
`TRACTOR_ENGINE`, and `MaxConcurrentDispatch` keeps a test engine from
taking every license seat of a shared license server ([tractor-spool][t-spool],
[Engine][t-engine]). No federation of engines, failover or shared queue
between engines is documented.

**Licensing.** The engine needs licenses to dispatch, not to start: the
seat count it acquires is the most commands it runs at once across the
farm. Idle blades and the Dashboard use none
([Getting Started][t-start], [Installation][t-install]). Licenses come from
a `pixar.license` file or a license server ([Engine][t-engine]).
RenderMan for Maya and RenderMan for Solaris include a Tractor license
([product page][t-product]).

## 9. Relevance to umbra

This section maps Tractor's documented behavior onto umbra's contract, as
*Running umbra on a farm* in [apps/umbra/README.md][farm],
[ADR 0053][adr53], [ADR 0026][adr26] and [ADR 0025][adr25] state it. It records what meets what; it decides
nothing.

| umbra | Tractor | What the documentation says of the pair |
|---|---|---|
| SIGTERM suspends: the run writes its checkpoint and exits 75 ([ADR 0053][adr53]) | The blade interrupts with SIGINT, then SIGTERM, then SIGKILL, `--killdelay` apart; `--no-sigint` starts at SIGTERM ([tractor-blade][t-blade]) | Under the default, umbra's first signal is SIGINT, which cancels nothing and starts its 5-second confirmation (`apps/umbra/README.md`); SIGTERM follows after the kill delay. Whether the escalation ever sends a second SIGINT is not documented. |
| A grace period between SIGTERM and SIGKILL ([ADR 0053][adr53]) | `--killdelay` per blade ([tractor-blade][t-blade]) | The delay is a blade setting, not a job or command attribute; its default is not documented. |
| Exit 75: suspended, requeue with the same command | Non-zero is an error; `-retryrc {75}` resets the command to Ready ([ops][t-ops]); `-resumewhile {exitcode 75}` relaunches it while it exits 75 ([chk][t-chk]) | Either names 75 per command. `CmdRetryrcRetryAttempts` caps the first, default 1 ([Engine][t-engine]); the pages state no cap on the second. |
| Exit 1: failed, may be retried | `CmdAutoRetryAttempts`, default 0 ([Engine][t-engine]) | Auto-retry applies to every non-zero code not in `CmdAutoRetryStopCodes`. |
| Exit 2: a usage error that a retry repeats | `CmdAutoRetryStopCodes` ([Release Notes][t-rn]) | 2 is not in the default stop list. |
| Exit 130: cancelled, by a confirmed SIGINT | Signal deaths are reported negative, and exits by SIGINT are not retried ([Job Scripting][t-script], [Engine][t-engine]) | umbra exits with status 130 rather than dying of SIGINT, so Tractor would see 130, not -2; 130 is not in the default stop list. |
| Exit 131 on SIGQUIT, after writing its stacks | Signal deaths are reported as the negative signal ([Job Scripting][t-script]) | umbra dies of SIGQUIT, so Tractor would see -3. |
| The checkpoint is `checkpoint` in the run directory, a multipart OpenEXR; a run resumes whenever it is there, without a flag ([ADR 0026][adr26] as revised by ADR 0039) | `%r` for a recover flag; `-resumewhile {testcheckpoint exr FILE}` reads an EXR for checkpoint data ([chk][t-chk], [ops][t-ops]) | umbra takes no recover flag. Which EXR data `testcheckpoint` reads is not documented, so whether it would recognize umbra's checkpoint is unknown. |
| A run resumes on any machine that sees the same `--root` (`apps/umbra/README.md`) | `-resumepin 0`, the default, lets a resume run on any matching blade ([ops][t-ops]) | Same freedom; `-resumepin 1` would pin it. |
| No time limit in umbra; the scheduler ends a run with SIGTERM ([ADR 0053][adr53]) | `-maxrunsecs` kills a command and records 10110 or 10111, which are in the default stop list ([ops][t-ops], [Release Notes][t-rn]) | The signal used by `-maxrunsecs` is not documented, nor is it said to go through the SIGINT/SIGTERM/SIGKILL escalation. |
| Progress and messages on stderr; stdout holds results only (`apps/umbra/diagnostics.md`) | Progress is scanned on stdout (`TR_PROGRESS nnn%`), logs capture both ([Job Scripting][t-script], [Logging][t-logging]) | umbra's progress line would reach the log but not the progress bar. |
| Hints, lines starting `hint:` on stderr ([ADR 0025][adr25]) | `FilterSubprocessOutputLine()` sees every output line ([Site Status Filter][t-ssf]) | A site filter could act on them; Tractor has no built-in meaning for them. |
| `stats.<frame>.json` in the run directory ([ADR 0053][adr53]) | Per-invocation rusage, times and exit code in the database; free-text `metadata` on job, task and command ([Glossary][t-glossary]) | Tractor documents no ingestion of a command's own figures file. |

## 10. What the sources leave open

- **Release dates.** The release notes give build numbers, not dates; 2.4
  (build 2091325) is the newest named, and Pixar's product page names only
  "Tractor 2".
- **Kill timing.** The default `--killdelay`, the signal used at
  `-maxrunsecs`, and which of 10110 and 10111 means too short or too long.
- **`testcheckpoint exr`.** What the blade reads in the EXR to decide it
  is a checkpoint.
- **The RenderMan progress format** the blade parses besides `TR_PROGRESS`.
- **Unresponsive blades.** The heartbeat interval and the timeout after
  which the engine retries a blade's tasks.
- **Events.** The subscription protocol for clients other than the
  Dashboard; no webhook or per-job email is documented.
- **Fair share over time and preemption.** Neither is described.
- **Inconsistencies.** The default tier priorities, the `MaxSlots` default,
  the spelling of `TR_EXIT_STATUS_terminate`, whether SIGINT exits are auto-
  retried, and the bundled Python and PostgreSQL versions differ between
  pages, as noted where each appears.

[t-home]: https://rmanwiki-27.pixar.com/space/TRA/22183944/Tractor+2
[t-about]: https://rmanwiki-27.pixar.com/space/TRA/22184339/About+Tractor
[t-impl]: https://rmanwiki-27.pixar.com/space/TRA/22184356/Implementation
[t-sysreq]: https://rmanwiki-27.pixar.com/space/TRA/22184362/System+Requirements
[t-rn]: https://rmanwiki-27.pixar.com/space/TRA/22184352/Release+Notes
[t-feat]: https://rmanwiki-27.pixar.com/space/TRA/22184354/Tractor+2+Features
[t-product]: https://renderman.pixar.com/tractor
[t-config]: https://rmanwiki-27.pixar.com/space/TRA/22184210/Configuration
[t-engine]: https://rmanwiki-27.pixar.com/space/TRA/22184316/Engine
[t-engcli]: https://rmanwiki-27.pixar.com/space/TRA/22184280/tractor-engine
[t-blade]: https://rmanwiki-27.pixar.com/space/TRA/22184274/tractor-blade
[t-spool]: https://rmanwiki-27.pixar.com/space/TRA/22184276/tractor-spool
[t-profiles]: https://rmanwiki-27.pixar.com/space/TRA/22184312/Server+Profiles
[t-adv]: https://rmanwiki-27.pixar.com/space/TRA/22184324/Advanced+Blade+Capability+Advertisement
[t-script]: https://rmanwiki-27.pixar.com/space/TRA/22184254/Job+Scripting
[t-ops]: https://rmanwiki-27.pixar.com/space/TRA/22184256/Job+Scripting+Operators
[t-json]: https://rmanwiki-27.pixar.com/space/TRA/22184264/JSON+Job+Scripting
[t-glossary]: https://rmanwiki-27.pixar.com/space/TRA/22184270/Glossary
[t-sched]: https://rmanwiki-27.pixar.com/space/TRA/22184302/Scheduling+Modes
[t-limits]: https://rmanwiki-27.pixar.com/space/TRA/22184308/Limits+Configuration
[t-crews]: https://rmanwiki-27.pixar.com/space/TRA/22184294/Crews
[t-login]: https://rmanwiki-27.pixar.com/space/TRA/22184322/Login+Management
[t-idle]: https://rmanwiki-27.pixar.com/space/TRA/22184258/Idle+Job+or+Task
[t-chk]: https://rmanwiki-27.pixar.com/space/TRA/22184310/Checkpoint-Resume+and+Incremental+Processing
[t-logging]: https://rmanwiki-27.pixar.com/space/TRA/22184250/Logging
[t-ssf]: https://rmanwiki-27.pixar.com/space/TRA/22184288/Site+Status+Filter
[t-joblist]: https://rmanwiki-27.pixar.com/space/TRA/22184214/Job+List+Pane
[t-graph]: https://rmanwiki-27.pixar.com/space/TRA/22184226/Task+Graph+Pane
[t-bladeinfo]: https://rmanwiki-27.pixar.com/space/TRA/22184224/Blade+Info+Pane
[t-tour]: https://rmanwiki-27.pixar.com/space/TRA/22184218/Tractor+UI+Tour
[t-admin]: https://rmanwiki-27.pixar.com/space/TRA/22184238/Admin
[t-connections]: https://rmanwiki-27.pixar.com/space/TRA/22184212/Connections
[t-menus]: https://rmanwiki-27.pixar.com/space/TRA/22184304/Custom+Menu+Items
[t-tq]: https://rmanwiki-27.pixar.com/space/TRA/22184306/tq%3A+Tractor+Query+tool
[t-cookbook]: https://rmanwiki-27.pixar.com/space/TRA/22184318/tq+Cookbook
[t-search]: https://rmanwiki-27.pixar.com/space/TRA/22184262/Search+Clauses
[t-query]: https://rmanwiki-27.pixar.com/space/TRA/22184266/Query+Python+API
[t-author]: https://rmanwiki-27.pixar.com/space/TRA/22184314/Job+Author+Python+API
[t-url]: https://rmanwiki-27.pixar.com/space/TRA/22184260/Tractor+URL+API
[t-nimby]: https://rmanwiki-27.pixar.com/space/TRA/22184284/NIMBY
[t-env]: https://rmanwiki-27.pixar.com/space/TRA/22184290/Blade+Environment+Configuration%3A+Keys+and+Handlers
[t-envh]: https://rmanwiki-27.pixar.com/space/TRA/22184298/Creating+a+custom+Environment+Handler
[t-dirmap]: https://rmanwiki-27.pixar.com/space/TRA/22184272/Directory+Mapping
[t-pg]: https://rmanwiki-27.pixar.com/space/TRA/22184296/PostgreSQL
[t-dbctl]: https://rmanwiki-27.pixar.com/space/TRA/22184286/tractor-dbctl
[t-start]: https://rmanwiki-27.pixar.com/space/TRA/22184334/Getting+Started
[t-install]: https://rmanwiki-27.pixar.com/space/TRA/22184336/Installation
[farm]: ../../apps/umbra/README.md#running-umbra-on-a-farm
[adr25]: ../adr/0025-a-run-ends-with-measured-hints.md
[adr26]: ../adr/0026-a-run-is-suspended-to-a-checkpoint.md
[adr53]: ../adr/0053-the-scheduler-limits-a-runs-time-through-sigterm.md
