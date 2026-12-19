# transport

The `transport` module is the transport between a coordinator node and its
render nodes. It holds three things:

- the one connection that a render node opens to its coordinator node;
- the framing of every message on that connection;
- the handshake that opens the connection.

The handshake refuses a peer of another build of umbra. The protocol has no
version of its own, so the build is all that the two ends compare. Then each
end proves that it holds the cluster token.

The transport runs over TCP between machines. The tests also run it in
memory, in one process, with no network. That transport in memory is a test
double that lives with the tests, in
`tests/network/transport/in_memory_transport.h`. The tests of `transport`,
`protocol`, `service` and `run` link it as
`umbra_network_transport_test_support`, and so does the connection
benchmark.

The module depends on `core`, `quantity`, `identity` and `diagnostic`. It
depends on `bridge::sodium` too, for the token's HMAC-SHA-256 and its
random nonces. An endpoint's address and port are `identity`'s
(`include/umbra/base/identity/network.h`). The build that a greeting
carries is `core`'s `Build` (`include/umbra/base/core/build.h`).

The decisions behind it:

- `docs/adr/0022-remote-devices-are-reached-over-tcp.md`
- `docs/adr/0024-workers-find-their-coordinator-by-mdns.md`
- `docs/adr/0031-a-cluster-runs-one-build-of-umbra.md`
- `docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`
- `docs/adr/0038-render-nodes-and-coordinators-prove-a-shared-token.md`
- `docs/adr/0057-the-protocol-has-no-version-of-its-own.md`
- `docs/adr/0077-a-hello-names-the-render-nodes-host.md`

## Public headers

In `include/umbra/network/transport/`:

- `message.h`: the kinds of message, and the largest payload of each. A
  receiver checks the payload's length before it reads the payload. The file
  also gives the largest greeting, and the longest string of its build. It
  gives the sizes of the token's nonces, proofs and messages too.
- `frame.h`: the frame of a message, little-endian. The frame's header holds
  the payload's length and the message's kind. The file also holds the reader
  that rebuilds messages from a stream of bytes.
- `connection.h`: a render node's one connection. It sends and receives
  framed messages, from any thread. It counts the messages, bytes and time
  that cross it. It counts the bytes sent as each byte leaves, so a send
  blocked on a peer that reads nothing shows. Over TCP, the connection also
  gives the state of its link:
  - the segments sent, and those sent again;
  - the round trip;
  - how far this machine lets a connection's buffers grow.
- `transport.h`: the handshake, and `Endpoint`, the address and port of a
  machine. It also declares a render node's `Link` of one connection, and
  the interface of the coordinator node's end, `Listener`.
- `token.h`: the cluster token. It says how the token's text is checked and
  its bytes wiped. It owns the challenge and response with which both ends
  prove that they hold the token.
- `tcp_transport.h`: the transport over TCP on IPv4. The coordinator node's
  end is `TcpListener`, and the render node's end is `TcpDialer`. Their
  connections set `TCP_NODELAY` and keepalive. Their socket buffers are
  sized for the bandwidth times the round trip, for the films.

## Private headers

In `src/network/transport/`:

- `handshake.h`: the greetings, and the token's challenge, answer and
  verdict, which both transports exchange. A hello names the render node's
  host after its build. A welcome ends at the build, as a build of 0.5.0
  or earlier reads it. It reads and writes them with no
  cryptography, so the fuzz target needs none.
- `authentication.h`: each end's steps of the token's exchange. It computes
  and checks the proofs.
- `tcp_connection.h`: a connection over a socket, and the socket options of
  a render node's connection.
- `bytes.h`: the protocol's little-endian integers.
