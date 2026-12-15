# discovery

How a coordinator and its render nodes find each other
(`docs/adr/0024-workers-find-their-coordinator-by-mdns.md`,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`): the
coordinator claims its cluster's name by mDNS, announces it and answers the
queries for it until its run ends; a render node looks for its cluster's
coordinator, ignores one that refused it at the handshake, as of another
build, and backs off while it cannot connect to it. It speaks mDNS
through the bridge `umbra::ext::mdns` and holds what the bridge leaves
out: umbra's service type, `_umbra._tcp.local.`, and the policy, when to
probe, query, answer and withdraw, what a conflict is, and when to try a
coordinator again. It depends on `core` and `ext::mdns`.

Each half is a state machine that takes the time and the messages heard as
arguments and says what to send and when, so that it runs without a
network or a clock, and a driver that runs it over the sockets. The tests
of both state machines, in `tests/discovery/`, drive them that way.

Public headers (`include/umbra/discovery/`):

- `cluster.h`: the service type, the cluster's name and its check, the
  TXT record of the coordinator's build, the coordinator as a render node
  finds it, the clock of every deadline, and the machine's host label,
  which a coordinator announces and a render node joins with.
- `responder.h`: the coordinator's state machine: probing, the tie-break of
  simultaneous probes, announcing, answering queries and conflicts.
- `announcer.h`: its driver: probes on the caller's thread, then announces
  and answers from a thread of its own, and withdraws when destroyed.
- `browser.h`: the render node's state machine: querying, the coordinator's
  records and their TTL, the backoff of its tries and
  the coordinator that refused it.
- `finder.h`: its driver: searches until a coordinator is ready to be
  connected to, and logs what it learns.

Private headers (`src/discovery/`): `names.h`, the comparison of DNS names
without regard to case; `exchange.h`, the wait and the receive both drivers
share.
