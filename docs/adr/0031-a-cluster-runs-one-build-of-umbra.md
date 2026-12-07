# A cluster runs one build of umbra

Revised by docs/adr/0057-the-protocol-has-no-version-of-its-own.md: the
protocol has no version at all, and the greeting no version field; its
section "The protocol is internal to a build" is superseded where it keeps
the version at 1.

This decision revises
docs/adr/0022-remote-devices-are-reached-over-tcp.md, on which coordinator
and worker pair and on what the protocol's version means.

A coordinator and its workers render the sample passes of one render
product into one film
(docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md,
docs/adr/0024-workers-find-their-coordinator-by-mdns.md). The merge is the
mean of every pass, so pass `s` must be the same computation on whichever
machine renders it. Two builds of umbra may compute it differently: a
corrected BSDF, another sampler, a light sampled another way. A film whose
passes came from two builds is an image of neither, and nothing in the image
says so.

So every machine of a cluster runs the same build of umbra: the same
version, built from the same commit. A coordinator and a worker pair only
when their builds are the same, and refuse each other at the handshake
otherwise, with an error that names both builds. A resume refuses the
checkpoint of another build for the same reason
(docs/adr/0026-a-run-is-suspended-to-a-checkpoint.md).

## The protocol is internal to a build

Both ends of every connection are then the same code. A change to the
protocol's frames, messages or payloads breaks nothing a user runs: it is
not a breaking change, takes no release of its own kind, and needs no
version. The protocol's version stays 1 and keeps its place in the
greeting; what tells two builds apart is the build the greeting carries.

Nothing in the protocol needs to be read by a build other than the one that
wrote it. Its bytes must be the same on every architecture a build runs on
(docs/adr/0029-linux-arm64-is-a-native-target.md), since a coordinator and
a worker of one build may be of two architectures.

## Considered options

- **Releases of one major version work together, and a change to the
  protocol is a major release.** It was the rule before this decision. It
  lets two releases share a frame, which the image forbids, and after 1.0.0
  it makes a major release of every render var, light shape or integrator
  setting that crosses the protocol.
- **A protocol that grows within a major version**: a receiver skips a
  message kind it does not know, and the greeting says what each end can
  do. It is machinery for pairing two builds, which this decision refuses
  to pair.
- **A render revision in the greeting**, a number raised by hand whenever a
  change alters what a pass computes, so that builds of one revision pair.
  It holds only as long as nobody forgets to raise it, and a forgotten
  raise gives a wrong image silently.
- **Pairing any two builds and documenting that images may differ.** The
  render would give no sign of which frames were rendered by a mixed
  cluster.

## Consequences

- Upgrading umbra on a cluster means upgrading every machine of it before
  the next run. A worker of another build is not part of the render.
- The move to 1.0.0 does not wait for the protocol to carry what the
  integrator needs, and no later change to the protocol decides a version.
- Tests of the protocol need not hold its bytes still from one build to the
  next. What they keep is that an encoding decodes to what was encoded, on
  every architecture.
