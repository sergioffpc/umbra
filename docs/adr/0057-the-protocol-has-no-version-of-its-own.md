# The protocol has no version of its own, and a few formats outlive a build

Revised by docs/adr/0069-quantities-carry-their-unit.md: the protocol
carries every duration as an `int64` of nanoseconds.

Revised by docs/adr/0070-the-txt-record-says-the-build.md. The TXT record
holds `version=` and `commit=` in place of `umbra=`. Its keys, which no
program reads, are no longer a one-way door.

Revised by docs/adr/0077-a-hello-names-the-render-nodes-host.md. A hello
ends with the host name of the render node's machine, after the commit. A
build of 0.5.0 or earlier reads such a hello as no greeting, and refuses it
without naming the later build. A later build reads an earlier hello as one
of no host, and refuses it naming both builds.

This decision supersedes what three decisions say of the protocol's
version:

- docs/adr/0031-a-cluster-runs-one-build-of-umbra.md, under which the
  version stays 1 and keeps its place in the greeting;
- docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md,
  under which the token's exchange makes the version 3;
- docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md, under which
  a field of `kBlock` changes the protocol without a new version.

It revises docs/adr/0024-workers-find-their-coordinator-by-mdns.md. Under
that ADR, a coordinator's TXT record holds `proto=<version>`, and a render
node ignores a coordinator of another version. It also revises what
docs/adr/0022-remote-devices-are-reached-over-tcp.md and
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md say of
the handshake checking a protocol version.

## Why

A cluster runs one build of umbra: the same version, built from the same
commit. The handshake refuses a peer of another build, by the build its
greeting carries (ADR 0031). So both ends of a connection that gets past
the greetings are the same code.

The protocol's version told nothing the build did not. Two builds of one
version refused each other by their builds. Two of different builds were
refused whatever their versions.

The version cost something instead:

- Three decisions said three things of when it moved.
  `include/umbra/cluster/message.h` said a fourth, and CONTRIBUTING gave a
  fifth number.
- Nobody could tell whether a change needed it.
- Discovery filtered on it too. So a render node ignored a coordinator for
  a number the handshake would have refused it for anyway. The render node
  did so with a message that named no build.

## The decision

A cluster's compatibility is its build alone. `kProtocolVersion` is gone.
With it go the greeting's version field, the `proto` key of the
coordinator's TXT record and the render node's filter on it.

A render node tries every coordinator of its cluster that it finds. A
coordinator of another build refuses it at the handshake, and each end
names both builds. The render node does not try that coordinator again
while it is announced, as before. Any change to the protocol's messages,
their kinds, their numbers or their payloads takes nothing but a new build.

No compatibility with earlier builds is kept:

- The greeting loses a field. So a build of 0.2.x and a later one read each
  other's greeting as no greeting. They fail as against a peer that is not
  umbra, rather than with both builds named.
- A render node of 0.2.x ignores a later coordinator, whose TXT record has
  no `proto`.

Both are accepted: every machine of a cluster is upgraded together anyway
(ADR 0031).

## What outlives a build

Some formats are read by another build, or by another program, than the
one that wrote them. They do not change with a build. A change to one is a
decision of its own:

- **The greeting's layout**, from this decision on. It is the frame's
  header (`include/umbra/cluster/frame.h`), the numbers of `kHello` and
  `kWelcome`, and the greeting's payload. The payload is the magic, the
  role, the session and the build's two strings
  (`include/umbra/cluster/message.h`). Two builds must read each other's
  greeting to refuse each other naming both. It is a one-way door: after a
  change, the builds before it and after it fail to refuse each other
  clearly.
- **The mDNS service type**, `_umbra._tcp`, **and its TXT key**, now
  `umbra=<version>` alone (`include/umbra/discovery/cluster.h`). Every
  build that browses the link reads every coordinator's announcement. It is
  also a one-way door: a render node that looks for another type finds no
  coordinator of an earlier build at all.
- **The run directory's file names.** penumbra reads `checkpoint` and
  `stats.<frame>.json` to tell whether a task completed or resumes
  (docs/adr/0056-a-tasks-run-directory-decides-its-state.md). penumbra also
  names its tasks after the run directory's own name, `<a>-<b>` or
  `<a>-<b>x<step>`.
- **The stats file's schema.** Its `schema` field versions it
  (`apps/umbra/diagnostics.md`). Scripts read it run after run.

The last two are two-way doors. Each is versioned, or read by a program
released with umbra. So a change is made and read again in one release.

### Amended: every schema is 1 in 0.X.Y, and the dry-run line has none

This record first listed a third two-way door, the line of `umbra render
--dry-run`. penumbra read it from whichever release a job's image held. The
line carried a `schema` field, 1, under the stats file's rule: adding a
field kept the schema, and any other change bumped it. The stats file's
schema had reached 4 under that rule.

The record now says:

- **Every schema is 1 while umbra's version is 0.X.Y.** That is the stats
  file's `schema`, and the bench results' `schema` of `python3 -m forge
  bench`. A change that adds, renames or removes a field, or changes what
  it holds, keeps it at 1. 0.X.Y already allows a breaking change in any
  release, and a schema bumped before 1.0 versions nothing a user relies
  on. So the stats file's schema went from 4 back to 1. `umbra stats`
  reads schema 1 alone, and refuses the reports of schemas 2 to 4. From
  1.0, adding a field keeps a schema, and any other change bumps it.
- **The dry-run line is not a format that outlives a build.** umbra and
  penumbra ship from one release, and a job's image must hold penumbra's.
  The line drops its `schema`, and carries umbra's build instead: its
  `version` and its `commit` in full, as a hello does
  (docs/adr/0077-a-hello-names-the-render-nodes-host.md). penumbra refuses
  a line of another version or commit than its own, and a line without
  them. Its message says that the job's image must hold penumbra's
  release.
- **A release stamps its commit into both programs.** The release image's
  build has no git checkout, so umbra's commit came out `unknown`. The image
  now takes the commit as a build argument, `UMBRA_COMMIT`. penumbra's
  wheel records the commit it is built from. penumbra run from its source
  tree has the commit `unknown`, as umbra built outside git does.

A checkpoint is not among them. It carries no format version, and a resume
demands the build that wrote it
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md). So a patch release
cannot resume a run suspended by the release before it. penumbra works
around that by pinning each job's image by digest
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md).

## Considered options

- **Name the rule in `message.h`**: the version moves when a message of a
  run changes. It keeps a number that decides nothing the build does not.
  The rule holds only while nobody forgets it.
- **Keep the version in the greeting, frozen at 3.** A field that never
  changes says nothing, and would invite someone to raise it.
- **Keep `proto` in the TXT record**, so that a render node skips a
  coordinator it cannot pair with before connecting. The records cannot say
  the build without a key that is a build's. The handshake refuses the
  coordinator at the first try anyway. It names both builds, which `proto`
  never did.

## Consequences

- Whether a change to the protocol needs anything is no longer a question.
  It needs a new build, which it is.
- A render node of a cluster connects to every coordinator it finds. One of
  another build costs it one refused handshake per announcement.
- The greeting's layout and the mDNS names are one-way doors. A change to
  either is a decision of its own, recorded as one.
- `umbra render --dry-run`'s line carries umbra's version and commit.
  penumbra refuses a job whose image is of another build than its own.
- A report of `umbra stats` written by a release of 0.X.Y may hold other
  fields than the next release's, under the same schema, 1.
- A 0.2.x machine and a later one do not pair. They may say so as a failed
  handshake rather than as two builds.
