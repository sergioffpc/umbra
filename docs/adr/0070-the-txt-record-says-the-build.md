# The TXT record says the build, for people who browse

This decision revises two records:

- docs/adr/0024-workers-find-their-coordinator-by-mdns.md, under which a
  coordinator's TXT record holds `umbra=<version>`;
- docs/adr/0057-the-protocol-has-no-version-of-its-own.md, which lists that
  key among the formats that outlive a build.

## Why

A cluster runs one build of umbra, a version built from a commit. The
handshake compares the two
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md). The TXT record said
only the version. Two builds of one version looked alike in it. So someone
who browses the network (`avahi-browse -r _umbra._tcp`) could not tell which
coordinator would refuse a render node of another build. They learned it
only when a render node was refused. The record's key, `umbra`, also repeated
the service type. TXT keys are scoped to their service type (RFC 6763,
section 6.4). So within `_umbra._tcp`, the key said nothing a plainer name
would not.

## The decision

A coordinator's TXT record holds its build, as two keys:

- `version=<MAJOR.MINOR.PATCH>`, umbra's version, which replaces `umbra=`;
- `commit=<commit>`, the commit it was built from, as
  `include/umbra/core/build_info.h` gives it: a full hash, `-dirty` after
  it when tracked files had changes, or `unknown`.

The keys are for people to read, and no program reads them. A render node
still tries every coordinator of its cluster that it finds. The handshake
stays where builds are told apart, as ADR 0057 decided. The record holds
nothing about the cluster token
(docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md), since
discovery is open to the whole network.

The record is at most about 70 bytes. That is well under the 200 that RFC
6763 (section 6.2) recommends. Each string is under the 255 bytes a TXT
string can hold.

## Considered options

- **One key, `build=<version>+<commit>`.** It follows the glossary's word.
  But it packs two values that a person reads apart into one, with a
  separator of umbra's own.
- **Keep `umbra=` and add `commit=`.** Nothing reads `umbra=`, so its name
  costs nothing to change. The record is read beside `commit`, where
  `version` says what it holds.
- **Let a render node skip a coordinator of another build by its TXT
  record.** ADR 0057 rejected the same filter on `proto`. The handshake
  refuses the coordinator at the first try anyway, naming both builds.

## Consequences

- `avahi-browse -r _umbra._tcp` shows each coordinator's version and commit.
- A coordinator of an earlier build is still found. Its record holds
  `umbra=`, which no build reads. The TXT keys are no longer a one-way door.
  A change to them is still a decision of its own, since people and their
  scripts read them.
