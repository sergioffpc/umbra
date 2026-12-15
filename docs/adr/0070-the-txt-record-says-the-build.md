# The TXT record says the build, for people who browse

This decision revises
docs/adr/0024-workers-find-their-coordinator-by-mdns.md, under which a
coordinator's TXT record holds `umbra=<version>`, and
docs/adr/0057-the-protocol-has-no-version-of-its-own.md, which lists that
key among the formats that outlive a build.

## Why

A cluster runs one build of umbra, a version built from a commit, and the
handshake compares the two
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md). The TXT record said
only the version, so someone who browses the network
(`avahi-browse -r _umbra._tcp`) could not tell which coordinator a render
node of another build would be refused by, two builds of one version
looking alike, until a render node was refused. Its key, `umbra`, also
repeated the service type: TXT keys are scoped to their service type
(RFC 6763, section 6.4), so within `_umbra._tcp` it said nothing a plainer
name would not.

## The decision

A coordinator's TXT record holds its build, as two keys:

- `version=<MAJOR.MINOR.PATCH>`, umbra's version, which replaces `umbra=`;
- `commit=<commit>`, the commit it was built from, as
  `include/umbra/core/build_info.h` gives it: a full hash, `-dirty` after
  it when tracked files had changes, or `unknown`.

They are for people to read, and no program reads them. A render node
still tries every coordinator of its cluster that it finds, and the
handshake stays where builds are told apart, as ADR 0057 decided. The
record holds nothing about the cluster token
(docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md):
discovery is open to the whole network.

The record is at most about 70 bytes, well under the 200 RFC 6763
(section 6.2) recommends, and each string under the 255 bytes a TXT
string can hold.

## Considered options

- **One key, `build=<version>+<commit>`.** It follows the glossary's word,
  but packs two values a person reads apart into one, with a separator of
  umbra's own.
- **Keep `umbra=` and add `commit=`.** Nothing reads `umbra=`, so its name
  costs nothing to change, and the record is read beside `commit`, where
  `version` says what it holds.
- **Let a render node skip a coordinator of another build by its TXT
  record.** ADR 0057 rejected the same filter on `proto`: the handshake
  refuses the coordinator at the first try anyway, naming both builds.

## Consequences

- `avahi-browse -r _umbra._tcp` shows each coordinator's version and
  commit.
- A coordinator of an earlier build is still found: its record holds
  `umbra=`, which no build reads. The TXT keys are no longer a one-way
  door; a change to them is still a decision of its own, since people and
  their scripts read them.
