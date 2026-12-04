# cluster

The transport between a coordinator and its render nodes
(`docs/adr/0022-remote-devices-are-reached-over-tcp.md`, ADR 0024,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`): the two
connections a render node opens to its coordinator, the framing of every message
on them, and the handshake that opens them and refuses a peer of another
build of umbra or another protocol version
(`docs/adr/0031-a-cluster-runs-one-build-of-umbra.md`). It runs over TCP
between machines, or in memory, in one process, with no network. It
depends only on `core`.

Public headers (`include/umbra/cluster/`):

- `message.h`: the protocol version, the kinds of message and the largest
  payload of each, checked before a payload is read; the largest greeting
  and the longest string of its build.
- `frame.h`: the frame of a message, its payload's length and its kind,
  little-endian, and the reader that rebuilds messages from a stream of
  bytes.
- `connection.h`: one connection, control or data, that sends and receives
  framed messages, from any thread, and counts the messages, bytes and time
  that cross it, the bytes sent as each leaves, so that a send blocked on
  a peer that reads nothing shows; over TCP, it also gives the state of its link: the
  segments sent and sent again, the round trip, and how far this machine
  lets a data connection's buffers grow.
- `transport.h`: the handshake, the `Build` of umbra each greeting
  carries, a render node's `Link` of two connections, and the interfaces of each
  end: the coordinator's `Listener`, the render node's `Dialer`.
- `tcp_transport.h`: the transport over TCP on IPv4: `TCP_NODELAY` on the
  control connection, socket buffers sized for the bandwidth times the
  round trip on the data connection.
- `in_memory_transport.h`: the transport in memory, deterministic, which
  never waits; a test closes a connection, or sends nothing, to make a
  network fail.

Private headers (`src/cluster/`): `handshake.h`, the greetings both
transports exchange; `tcp_connection.h`, a connection over a socket and the
socket options of each role; `bytes.h`, the protocol's little-endian
integers.
