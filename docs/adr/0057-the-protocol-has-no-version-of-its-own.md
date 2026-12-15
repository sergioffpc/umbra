# The protocol has no version of its own, and a few formats outlive a build

Revised by docs/adr/0069-quantities-carry-their-unit.md: the protocol
carries every duration as an `int64` of nanoseconds.

Revised by docs/adr/0070-the-txt-record-says-the-build.md: the TXT record
holds `version=` and `commit=` in place of `umbra=`, and its keys, which no
program reads, are no longer a one-way door.

This decision supersedes what three decisions say of the protocol's
version: docs/adr/0031-a-cluster-runs-one-build-of-umbra.md, under which
the version stays 1 and keeps its place in the greeting;
docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md, under
which the token's exchange makes the version 3; and
docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md, under which
a field of `kBlock` changes the protocol without a new version. It revises
docs/adr/0024-workers-find-their-coordinator-by-mdns.md, under which a
coordinator's TXT record holds `proto=<version>` and a render node ignores
a coordinator of another, and what
docs/adr/0022-remote-devices-are-reached-over-tcp.md and
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md say of
the handshake checking a protocol version.

## Why

A cluster runs one build of umbra, the same version built from the same
commit, and the handshake refuses a peer of another build by the build its
greeting carries (ADR 0031). Both ends of a connection that gets past the
greetings are then the same code. The protocol's version told nothing the
build did not: two builds of one version refused each other by their
builds, and two of different builds were refused whatever their versions.
It cost something instead: three decisions said three things of when it
moved, `include/umbra/cluster/message.h` a fourth, CONTRIBUTING a fifth
number, and nobody could tell whether a change needed it. Discovery
filtered on it too, so a render node ignored a coordinator for a number the
handshake would have refused it for anyway, and with a message that named
no build.

## The decision

A cluster's compatibility is its build alone. `kProtocolVersion` is gone,
and with it the greeting's version field, the `proto` key of the
coordinator's TXT record and the render node's filter on it. A render node
tries every coordinator of its cluster that it finds; one of another build
refuses it at the handshake, each end naming both builds, and the render
node does not try it again while it is announced, as before. Any change to
the protocol's messages, their kinds, their numbers or their payloads
takes nothing but a new build.

No compatibility with earlier builds is kept. The greeting loses a field,
so a build of 0.2.x and a later one read each other's greeting as no
greeting, and fail as against a peer that is not umbra rather than with
both builds named; a render node of 0.2.x ignores a later coordinator,
whose TXT record has no `proto`. Both are accepted: every machine of a
cluster is upgraded together anyway (ADR 0031).

## What outlives a build

Some formats are read by another build, or by another program, than the
one that wrote them. They do not change with a build, and a change to one
is a decision of its own:

- **The greeting's layout**, from this decision on: the frame's header
  (`include/umbra/cluster/frame.h`), the numbers of `kHello` and
  `kWelcome`, and the greeting's payload, the magic, the role, the session
  and the build's two strings (`include/umbra/cluster/message.h`). Two
  builds must read each other's greeting to refuse each other naming both.
  It is a one-way door: a change makes the builds before it and after it
  fail to refuse each other clearly.
- **The mDNS service type**, `_umbra._tcp`, **and its TXT key**, now
  `umbra=<version>` alone (`include/umbra/discovery/cluster.h`): every
  build that browses the link reads every coordinator's announcement. Also
  a one-way door: a render node that looks for another type finds no
  coordinator of an earlier build at all.
- **The run directory's file names**: `checkpoint` and
  `stats.<frame>.json`, which penumbra reads to tell whether a task
  completed or resumes
  (docs/adr/0056-a-tasks-run-directory-decides-its-state.md), and the run
  directory's own name, `<a>-<b>` or `<a>-<b>x<step>`, which penumbra
  names its tasks after.
- **The stats file's schema**, versioned by its `schema` field
  (`apps/umbra/README.md`), which scripts read run after run.
- **The dry-run line**, `umbra render --dry-run`'s JSON, which penumbra
  reads from whichever release a job's image holds. It gains a `schema`
  field, 1, under the stats file's rule: adding a field keeps it, renaming
  or removing one, or changing what it holds, bumps it. penumbra refuses a
  line of a schema it does not know, or of none.

The last three are two-way doors: each is versioned or read by a program
released with umbra, so a change is made and read again in one release.

A checkpoint is not among them: it carries no format version, and a resume
demands the build that wrote it
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md), so a patch release
cannot resume a run suspended by the release before it. penumbra works
around it by pinning each job's image by digest
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

## Considered options

- **Name the rule in `message.h`**: the version moves when a message of a
  run changes. It keeps a number that decides nothing the build does not,
  and a rule that holds only while nobody forgets it.
- **Keep the version in the greeting, frozen at 3.** A field that never
  changes says nothing, and would invite someone to raise it.
- **Keep `proto` in the TXT record**, so that a render node skips a
  coordinator it cannot pair with before connecting. The records cannot
  say the build without a key that is a build's, and the handshake refuses
  the coordinator at the first try anyway, naming both builds, which `proto`
  never did.

## Consequences

- Whether a change to the protocol needs anything is no longer a question:
  it needs a new build, which it is.
- A render node of a cluster connects to every coordinator it finds, and
  one of another build costs it one refused handshake per announcement.
- The greeting's layout and the mDNS names are one-way doors; a change to
  either is a decision of its own, recorded as one.
- `umbra render --dry-run`'s line carries `schema`, and penumbra refuses a
  job whose image prints another.
- A 0.2.x machine and a later one do not pair, and may say so as a failed
  handshake rather than as two builds.
