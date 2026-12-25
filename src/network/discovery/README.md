# discovery

The machines that share the work of a render form a cluster: one coordinator
node, which hands out the work, and its render nodes, which do it. To connect,
a render node needs the coordinator node's address and port. The discovery
module finds them from the cluster's name, so nobody has to type them
(`docs/adr/0024-workers-find-their-coordinator-by-mdns.md`,
`docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md`):

- The coordinator node asks the local network whether its cluster's name is
  taken. If nobody has it, the coordinator node announces the name, and answers
  whoever asks for it until its run ends.
- A render node asks the local network for coordinator nodes, and picks the one
  of its cluster. If it cannot connect, or is unable to go on with the run
  it joined, it waits longer after each try. It leaves alone a coordinator node
  that refused it, such as one of another build.

Start with `cluster.h`, which explains discovery as a whole.

The messages are those of mDNS, which `include/umbra/base/bridge/mdns/records.h`
explains. The bridge `umbra::base::bridge::mdns` writes, reads, sends and
receives them. The module holds what the bridge leaves out:

- umbra's service type, `_umbra._tcp.local.`, the name under which every
  coordinator node is found;
- when to probe, query, answer and withdraw;
- what to do when two machines want one name;
- when to try a coordinator node again.

It depends on `core`, `quantity`, `identity`, `diagnostic`, `thread` and
`bridge::mdns`. It depends on `transport` too, for the endpoint a render
node connects to.

Each side has two parts. A state machine takes the time and the messages heard
as arguments, and says what to send and when. So it runs without a network or a
clock, and the tests in `tests/network/discovery/` play it through hours in an
instant. A driver runs the state machine over the sockets.

| Side | State machine | Driver |
|---|---|---|
| Coordinator node | `Responder` | `Announcer` |
| Render node | `Browser` | `Finder` |

Public headers (`include/umbra/network/discovery/`):

- `cluster.h`: what a cluster is. `ClusterName` is a cluster's name, which only
  its check makes. `CoordinatorNode` is the coordinator node as a render node
  finds it, with its host's name and its endpoint. The header also has the
  service type, the TXT record that says a coordinator node's build, the clock
  of every deadline, and the name of this machine.
- `responder.h`: how a coordinator node claims its cluster's name. It covers
  probing, two machines that probe at once, announcing, answering and conflicts.
- `announcer.h`: the claim over the network. It probes on the caller's thread,
  then announces and answers from a thread of its own. It withdraws the
  announcement when destroyed.
- `browser.h`: how a render node searches. It covers asking, how long an answer
  is believed, the backoff between tries, and a coordinator node that refuses.
- `finder.h`: the search over the network. It waits until a coordinator node is
  ready to be connected to, and logs what it learns.

Private headers (`src/network/discovery/`):

- `names.h`: DNS names, compared without regard to case and taken apart;
- `exchange.h`: the wait and the receive that both drivers share.
