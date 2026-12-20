# discovery

The discovery module lets a coordinator node and its render nodes find each
other on the network
(`docs/adr/0024-workers-find-their-coordinator-by-mdns.md`,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`):

- The coordinator node claims its cluster's name by mDNS. It announces the
  name, and answers the queries for it until its run ends.
- A render node looks for its cluster's coordinator node. It ignores a
  coordinator node that refused it at the handshake, such as one of another
  build. It backs off while it cannot connect to the coordinator node.

The module speaks mDNS through the bridge `umbra::base::bridge::mdns`. It
holds what the bridge leaves out:

- umbra's service type, `_umbra._tcp.local.`;
- the policy: when to probe, query, answer and withdraw;
- what a conflict is;
- when to try a coordinator node again.

It depends on `core`, `quantity`, `identity`, `diagnostic`, `thread` and
`bridge::mdns`. It depends on `transport` too, for the endpoint a render
node connects to.

Each half of discovery has two parts. A state machine takes the time and the
messages heard as arguments, and says what to send and when. So it runs
without a network or a clock. A driver runs the state machine over the
sockets. The tests in `tests/network/discovery/` drive both state machines
without a network.

Public headers (`include/umbra/network/discovery/`):

- `cluster.h`: the service type, and `ClusterName`, a cluster's name, which
  only its check makes. It holds the TXT record of a coordinator node's
  build. It also holds the coordinator node as a render node finds it, with
  its host's name and its endpoint. It holds the clock of every deadline,
  and the machine's host label. A coordinator node announces that label,
  and a render node joins with it.
- `responder.h`: the coordinator node's state machine. It covers probing,
  the tie-break of simultaneous probes, announcing, and answering queries
  and conflicts.
- `announcer.h`: the coordinator node's driver. It probes on the caller's
  thread, then announces and answers from a thread of its own. It withdraws
  the announcement when destroyed.
- `browser.h`: the render node's state machine. It covers querying, the
  coordinator node's records and their TTL, the backoff of the render node's
  tries, and the coordinator node that refused it.
- `finder.h`: the render node's driver. It searches until a coordinator node
  is ready to be connected to, and logs what it learns.

Private headers (`src/network/discovery/`):

- `names.h`: the comparison of DNS names without regard to case;
- `exchange.h`: the wait and the receive that both drivers share.
