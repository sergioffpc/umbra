# A hello names the render node's host

This decision revises two records:

- docs/adr/0057-the-protocol-has-no-version-of-its-own.md, which lists the
  greeting's layout among the formats that outlive a build. A hello gains a
  field after the commit: the host name of the render node's machine.
- docs/adr/0076-waits-on-fuse-mounts-are-sampled-from-system-calls.md,
  under which `umbra render` shows the sampled waits of its own process
  alone. Its IO line now counts those of the render nodes of its machine
  too, the one it forks among them.

## Why

`umbra render` is two processes
(docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md). The
coordinator node draws the live progress. The render node it forks loads
the stage and reads the textures. Each process's wait sampler samples its
own threads (ADR 0076). So on a virtiofs mount the IO line showed `disk`
near 0% blocked while the forked render node loaded the stage, the case
ADR 0076 set out to show.

The render node's sampled waits reach the coordinator node in its
heartbeat, as its devices' figures do
(docs/adr/0074-the-progress-shows-the-machines-io.md). Two things stood in
the way:

- A render node's heartbeat started once the coordinator node accepted it.
  The stage's load, the longest wait on a mount, came before.
- The coordinator node learned a render node's host from its join, after
  the load. The IO line is the coordinator node's machine's. Only a render
  node of that machine waits on its disk, and the host tells which.

A render node knows its host before it connects. The greeting is the first
message, and the coordinator node reads it before anything else.

## The decision

1. **Two messages take the names of the dialog they belong to.** `kJoin`
   is `kReady`: the render node has opened the stage, and is ready to
   render. `kLeave` is `kBye`: it closes the dialog that `kHello` and
   `kWelcome` open. Their numbers stay. The diagnostics still say that a
   render node joined and left.
2. **A hello ends with the host.** After the commit, a hello holds the host
   name of the render node's machine: a little-endian 32-bit length, then 1
   to 255 bytes of printable ASCII. 255 is the most bytes of a DNS name
   (RFC 1035, section 2.3.4). The largest greeting grows from 276 bytes to
   535. `kReady` no longer holds the host.

   A hello of the build "1.2" at commit "abc", that asks for an id, from
   the host "render-01":

   ```text
   55 4d 42 52  01 00 00 00  00 00 00 00    "UMBR", role 1, id 0
   03 00 00 00  31 2e 32                    the version, "1.2"
   03 00 00 00  61 62 63                    the commit, "abc"
   09 00 00 00  72 65 6e 64 65 72 2d 30 31  the host, "render-01"
   ```

3. **A welcome holds no host.** It ends at the commit, as every greeting
   did. The coordinator node's host tells the render node nothing it uses.
   A welcome that ends at the commit stays one that every build reads. So a
   build released before the host reads the welcome of a refusal, and names
   both builds.
4. **A greeting that ends at the commit names no host.** The reader takes
   it as a greeting of an empty host. A host's field of no bytes is
   refused, so that a greeting has one encoding.
5. **A render node beats from the run on.** Its heartbeat starts when it
   has the run (`kRun`), and goes on every second until it leaves. Until it
   is ready, a heartbeat holds the sampled waits alone. The coordinator node
   hears it and keeps the render node joining: no passes, no place in the
   cluster map, no line in the progress. Any other message but `kReady` and
   `kBye` still turns it away. The rules of silence do not change (amended
   below).
6. **The heartbeat carries the sampled waits.** `NodeHeartbeat` gains the
   time the render node's sampler caught on the disk and on the network
   mounts. Each is cumulative, in nanoseconds on the wire, and absent
   without a source. Cumulative times survive a lost heartbeat.
7. **The IO line counts the render nodes of its machine.** The coordinator
   node puts each heartbeat's waits on a board, under the render node's
   number and host (`include/umbra/base/machine/live_waits.h`). A render
   node's share is the growth of its time between its last two heartbeats,
   over the time between them. For each resource, `blocked` is the largest
   of the PSI share, the process's own sampled share, and the share of each
   render node whose host is the coordinator node's. The shares may overlap
   and are never added. A render node that leaves or is lost counts no
   more. A render node of another machine changes nothing on the line.
   `umbra join` shows its own waits, as before.

### Amended: a joining render node is judged silent

Decision 5 first left the rules of silence as they were. The coordinator
node judged the silence of an accepted render node alone, since before
this decision a joining one sent nothing until it was ready. A joining
render node that hung, or was stopped, then stayed joining for good. Its
kernel still answered TCP, so keepalive never closed its connection. While
a render node joined, the run checked neither that some device fits the
frame nor whether to give up on the render node `umbra render` forked. So
a hung join could hold the run for ever (#1149).

The record now says: **a joining render node silent for 5 s is lost, as an
accepted one is.** Its silence counts from the moment the coordinator node
sends it the run. It beats from then on, while it opens its stage too, so
a slow stage loses no render node. The coordinator node warns that it lost
the render node before it joined, closes its connection, and forgets it.
Without a cluster, that render node is the one `umbra render` forked. Its
process may still run, hung, but it joins no more. So the run fails, as it
does once the forked render node ends before it joins, and the parent
kills the child.

### Amended: a joining render node judges the silence too

The coordinator node first sent its heartbeats only to the render nodes that
it had accepted. So a render node could not tell a coordinator node that hung
before the acceptance from one that was busy, and waited for it without a
limit (#1328).

The record now says: **the coordinator node beats from the run on, as the
render node does.** The render node counts the silence from the moment it has
the run. It reads nothing while its stage opens. So it judges the silence once
the stage is open, after it has read the heartbeats that came meanwhile, and a
slow stage loses no coordinator node.

## What each build makes of the other's hello

Builds 0.5.0 and earlier read a greeting as the magic, two 32-bit fields
and the build's two strings, with no byte after the commit. They refuse a
payload over 276 bytes before reading it.

- **A hello with the host reaches a build without it.** That build reads
  the bytes after the commit as no greeting. It warns `refused a connection
  from <address>: the handshake failed: the peer sent no umbra hello`, and
  closes the connection without a welcome. A hello over 276 bytes, of a
  host of more than about 200 bytes, is refused at its frame instead, to
  the same end. The render node fails with `the handshake failed: the
  connection closed before the welcome`. `umbra join` warns `Cannot join
  <coordinator node>`, and tries again after 1 s, doubling up to 30 s.
  Neither end names the other's build.
- **A hello without the host reaches a build with it.** The build reads it
  as a hello of no host, compares the builds, and refuses it. Its welcome
  names its own build and ends at the commit, which the earlier build
  reads. Both ends name both builds, as before.

No layout of a hello carries a host that the earlier builds read as a
greeting. They take a greeting whole: two fixed fields, two strings, and
nothing after. The only room is inside a string of the build. A host there
would make an earlier build name a build that is not one. So the refusal
that names both builds holds one way, from a later coordinator node to an
earlier render node, and not the other.

## Considered options

- **The host in a message after the token's proof.** The greeting would
  keep its layout, and a render node of a later build would still be
  refused by an earlier one naming both builds. But a render node would
  then say who it is in two messages, and the coordinator node would hold a
  link with no host between the two.
- **The host inside the commit's string, as "abc render-01".** An earlier
  coordinator node would refuse the hello naming both builds. But it would
  name a build that does not exist, and every build would parse a field
  that holds two things.
- **A hello that retries without the host.** A render node whose hello is
  refused without a welcome would greet again, as an earlier build does. A
  hello would then have two layouts in one build, and a failed handshake
  would cost a second connection.
- **The coordinator node's host in the welcome.** No render node uses it,
  and a welcome that ends at the commit is read by every build.
- **A share of the last second on the wire, as a GPU's.** A heartbeat that
  is lost would leave a second uncounted. A cumulative time says the same
  at the next heartbeat.
- **The sum of the shares of two processes.** Two processes may wait in
  the same instant. Their union lies between the larger share and the sum.
  The larger never overstates.

## Consequences

- On a virtiofs mount, `umbra render`'s IO line shows the forked render
  node's waits while it loads the stage and reads the textures.
- A render node of a later build is refused by a coordinator node of 0.5.0
  or earlier without either naming the other's build. The coordinator
  node's TXT record still says its build
  (docs/adr/0070-the-txt-record-says-the-build.md). A cluster upgrades
  every machine together (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md).
- The coordinator node's log names a render node by its host from its
  hello on: "render node 2 (render-02)".
- A render node's heartbeat grows by 2 bytes, or 18 with a sampler's
  source.
- The greeting's layout stays a one-way door. The host is the one field a
  build may lack.
