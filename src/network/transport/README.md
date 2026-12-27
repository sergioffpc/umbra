# transport

How a coordinator node and its render nodes talk over a network. The
coordinator node is the process that directs a render. The render nodes are
other processes, often on other machines, that do the work. Each render node
opens one connection to its coordinator node, and every message between the two
crosses it
([ADR 0037](../../../docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)).

## From a connection to a message

1. The coordinator node listens at an address and a port (`TcpListener`). A
   render node connects to it (`TcpDialer`). TCP gives the two a stream of
   bytes in each direction, whole and in order.
2. The handshake tells each end who is at the other. The render node sends a
   hello, and the coordinator node answers with a welcome. Both hold the build
   of umbra that sends them. Two different builds refuse each other
   ([ADR 0031](../../../docs/adr/0031-a-cluster-runs-one-build-of-umbra.md)).
3. Each end proves that it holds the cluster token, the secret of the cluster's
   machines, without sending it
   ([ADR 0038](../../../docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md)).
4. Each end gets a `Link`: the connection, the render node's id and host, and
   the address of the other end.
5. From then on, either end sends messages through the `Connection`. Each
   message crosses in a frame, with a header that says how long the message is
   and what kind it is.

What the messages after the handshake say is not decided here, but in
`network/protocol`.

The token proves that the other end belongs, as the connection opens. The
messages after that are not encrypted, and carry no proof of who sent them. A
cluster on a network that others can reach runs inside a private network or a
VPN.

## The module

The module depends on `core`, `quantity`, `identity` and `diagnostic`. It also
depends on `bridge::sodium`, for the tags that prove the token and for random
bytes.

Public headers (`include/umbra/network/transport/`):

- `transport.h`: `Endpoint`, the address and port of a process, `Link`, and
  `Listener`, the coordinator node's end of any transport. This file owns what
  a connection is, and the handshake.
- `frame.h`: the header of a message, and `FrameReader`, which puts messages
  together again from the stream. This file owns message framing, and the order
  of a number's bytes.
- `message.h`: the kinds of message, and the largest payload of each. The
  receiver checks the length before it makes room for the message. The file
  also gives the sizes of the handshake's messages.
- `connection.h`: `Connection`, which sends and receives whole messages from any
  thread, and counts what crosses. Over TCP, it also gives the state of the
  link: the segments sent and those sent again, the round trip, how far the
  buffers may grow, and the bytes not yet sent. This file owns those figures.
- `token.h`: `ClusterToken`, checked as it is read and wiped after use. This
  file owns the challenge and response, and says what the token does not
  protect.
- `tcp_transport.h`: `TcpListener` and `TcpDialer`, over TCP on IPv4. This file
  owns how umbra sets up TCP: small messages that leave at once, buffers that
  hold enough bytes in flight, a limit on the bytes not yet sent, so that a
  small message waits little behind a film, and keepalive.

Private headers (`src/network/transport/`):

- `handshake.h`: sends, reads and checks the messages of the handshake. It uses
  no cryptography, so the fuzz target of these messages needs none.
- `authentication.h`: each end's steps of the token's exchange, which make and
  check the proofs.
- `tcp_connection.h`: a `Connection` over a socket, and the options of the
  socket.
- `bytes.h`: numbers as bytes, and back.

## Tests

The tests also run the transport in memory, in one process and with no network
(`tests/network/transport/in_memory_transport.h`). umbra itself never runs over
it. The tests of `transport`, `protocol`, `service` and `run` link it as
`umbra_network_transport_test_support`, and so does the connection benchmark.

## Decisions

The other decisions behind the module:

- [ADR 0022](../../../docs/adr/0022-remote-devices-are-reached-over-tcp.md):
  other machines are reached over TCP.
- [ADR 0024](../../../docs/adr/0024-workers-find-their-coordinator-by-mdns.md):
  how a render node finds its coordinator node.
- [ADR 0057](../../../docs/adr/0057-the-protocol-has-no-version-of-its-own.md):
  the messages have no version. The build is all that two ends compare.
- [ADR 0077](../../../docs/adr/0077-a-hello-names-the-render-nodes-host.md): a
  hello names the render node's host.
