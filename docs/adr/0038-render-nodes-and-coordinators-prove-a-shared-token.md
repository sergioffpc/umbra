# Render nodes and coordinators prove a shared cluster token, and the network keeps the traffic private

Revised by docs/adr/0057-the-protocol-has-no-version-of-its-own.md: the
protocol has no version, so the exchange no longer makes it 3, and the
coordinator checks the build alone.

The command `umbra render-node` this ADR names is now `umbra join`.

This decision revises docs/adr/0022-remote-devices-are-reached-over-tcp.md.
Under ADR 0022, the connections carry no authentication of their own. An
untrusted network is the operator's tunnel to cross. This decision also
revises docs/adr/0024-workers-find-their-coordinator-by-mdns.md, under
which nothing in discovery is authenticated.

Discovery stays open: any machine can still see a coordinator's
announcement. Joining does not stay open. A coordinator and a render node
that hold a cluster token prove it to each other before any run crosses
their connection. Confidentiality stays the network's.

## Why

Any machine that reaches a coordinator's port could join it as a render
node. On `--cluster`, the coordinator announces where it listens. The
coordinator checks the build
(docs/adr/0031-a-cluster-runs-one-build-of-umbra.md) and the stage's
identity. That check refuses a render node that would render wrongly. It
does not refuse one that should not be there. A stray or hostile peer
could:

- take blocks of passes;
- send films the coordinator folds into the image;
- reach the network parsers past the handshake.

A peer posing as a coordinator could have a render node open a stage of
its naming.

## The cluster token

Every machine of a cluster holds the same secret, the cluster token. It
comes from `UMBRA_CLUSTER_TOKEN`, or from the file of
`--cluster-token-file`, which only its owner may access. The child of
`umbra render`'s fork holds its parent's token. The token never crosses
the network.

After the greetings, each end proves it holds the token. It sends the
HMAC-SHA-256 tag of a nonce the other end drew for this connection. The
nonce is of 256 bits, from the system's secure random generator:

```text
render node                                   coordinator
hello                                ────►    checks the version and build
                                     ◄────    welcome
                                     ◄────    challenge: has a token, Nc
answer: has a token, Nr,             ────►    checks it, in constant time
  HMAC(token, "umbra render node proof" ‖ Nc ‖ Nr ‖ hello)
                                     ◄────    verdict: accepted,
checks it, in constant time                     HMAC(token, "umbra coordinator
                                                proof" ‖ Nr ‖ Nc);
                                              or refused, and why
```

The render node's proof covers its hello, so that it vouches for the build
it claimed. The coordinator proves itself too, so that a render node never
renders for a coordinator without the token. The two labels keep either
proof from being taken for the other. A fresh nonce makes an answer
recorded on one connection worthless on the next.

Without a token on either end, a cluster connects as it always did.
`umbra render --cluster` and `umbra render-node` each warn once at startup
that the cluster is open to any machine on the network. When only one end
has a token, both ends refuse, each naming why. A refusal is permanent, as
a refusal of another build is. A render node ignores that coordinator
until it is replaced. The exchange adds three messages to the handshake,
so the protocol version is 3.

## The cryptography is libsodium's

umbra writes no cryptography. Three things come from libsodium:

- HMAC-SHA-256 (`crypto_auth_hmacsha256_*`);
- the comparison in constant time (`sodium_memcmp`);
- the random bytes (`randombytes_buf`).

umbra reaches them through the bridge `umbra::ext::sodium`, which
initializes libsodium once at startup. libsodium is small, audited
(version 1.0.12, by Cryptography Engineering, 2017) and maintained. It is
ISC-licensed. It provides exactly these three functions, with nothing to
configure. It is built from its release tag as a submodule, as every
dependency is.

## Considered options

- **Mutual TLS.** It would authenticate the two ends and encrypt the
  traffic too. It needs a certificate authority, a certificate and key per
  machine, and their expiry and revocation. A render farm operator would
  have to run all of that. It would also encrypt every film, hundreds of
  megabytes a frame, on CPUs that are rendering. A cluster on an untrusted
  network gets confidentiality more cheaply from WireGuard, Tailscale or a
  private VLAN. The operator already runs those.
- **Sending the token, or its hash.** Anyone who reads the network would
  learn what to send. A challenge proves the token without revealing it.
- **A password-authenticated key exchange (SPAKE2, OPAQUE).** It resists
  offline guessing of a weak password from a recorded exchange. A cluster
  token is generated, not remembered, and of at least 16 characters. So a
  recorded exchange gives a guesser nothing to work with. A PAKE would add
  a protocol and its review for no gain.
- **A token per render node.** It would let one machine be revoked alone.
  The cost is a list on the coordinator to keep. A cluster's machines are
  one administrative domain. Rotating the shared token revokes them all,
  which is enough for now.
- **OpenSSL.** Its API is large and its defaults many. HMAC and random
  bytes are a few functions of libsodium.

## Consequences

- A cluster with a token admits only the machines that hold it, and a
  render node renders only for a coordinator that holds it.
- The traffic after the handshake is neither encrypted nor authenticated
  per message. A peer that can alter packets in flight can relay a
  handshake and then change what follows. A cluster on a network its
  machines do not trust runs inside a private network or a VPN, as
  `apps/umbra/README.md` says.
- mDNS stays unauthenticated. A peer can still see a coordinator. A peer
  can also announce a cluster's name first and keep the real coordinator
  from claiming it. A peer can no longer have a render node render for it.
- The token is a secret to keep: a file readable by its owner alone, or a
  variable in the environment of umbra's processes.
- Rotating a token means restarting every machine of the cluster with the
  new one.
