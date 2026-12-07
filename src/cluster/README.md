# cluster

The transport between a coordinator and its render nodes
(`docs/adr/0022-remote-devices-are-reached-over-tcp.md`, ADR 0024,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`): the one
connection a render node opens to its coordinator, the framing of every message
on it, and the handshake that opens it and refuses a peer of another
build of umbra (`docs/adr/0031-a-cluster-runs-one-build-of-umbra.md`; the
protocol has no version of its own,
`docs/adr/0057-the-protocol-has-no-version-of-its-own.md`), then has each end
prove it holds the cluster token
(`docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md`). It
runs over TCP between machines, or in memory, in one process, with no
network. It depends on `core`, and on `ext::sodium` for the token's
HMAC-SHA-256 and random nonces.

Public headers (`include/umbra/cluster/`):

- `message.h`: the kinds of message and the largest
  payload of each, checked before a payload is read; the largest greeting
  and the longest string of its build; the sizes of the token's nonces,
  proofs and messages.
- `frame.h`: the frame of a message, its payload's length and its kind,
  little-endian, and the reader that rebuilds messages from a stream of
  bytes.
- `connection.h`: a render node's one connection, that sends and receives
  framed messages, from any thread, and counts the messages, bytes and time
  that cross it, the bytes sent as each leaves, so that a send blocked on
  a peer that reads nothing shows; over TCP, it also gives the state of its link: the
  segments sent and sent again, the round trip, and how far this machine
  lets a connection's buffers grow.
- `transport.h`: the handshake, the `Build` of umbra each greeting
  carries, a render node's `Link` of one connection, and the interfaces of each
  end: the coordinator's `Listener`, the render node's `Dialer`.
- `token.h`: the cluster token, how its text is checked and its bytes
  wiped, and the challenge-response with which both ends prove they hold
  it.
- `tcp_transport.h`: the transport over TCP on IPv4: `TCP_NODELAY`, and
  socket buffers sized for the bandwidth times the round trip, for the
  films.
- `in_memory_transport.h`: the transport in memory, deterministic, which
  never waits; a test closes a connection, or sends nothing, to make a
  network fail. No production code includes it: it is public because the
  tests of other modules, `remote`'s and `coordinator`'s, and the
  connection benchmark run their coordinators and render nodes over it,
  and a test reaches a module through its public headers only.

Private headers (`src/cluster/`): `handshake.h`, the greetings and the
token's challenge, answer and verdict both transports exchange, read and
written with no cryptography, so that the fuzz target needs none;
`authentication.h`, each end's steps of the token's exchange, its proofs
computed and checked; `tcp_connection.h`, a connection over a socket and the
socket options of each role; `bytes.h`, the protocol's little-endian
integers.
