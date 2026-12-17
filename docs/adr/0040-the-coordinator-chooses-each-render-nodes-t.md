# The coordinator chooses each render node's T

Revised by docs/adr/0057-the-protocol-has-no-version-of-its-own.md: the
protocol has no version, so no field of it needs one.

This decision revises
docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md. Under
ADR 0037, T is how often a render node sends a partial film. T was the
loopback's or the network's, by where the render node connected from: 1 s
and 30 s by default. `--film-interval=<loopback>,<network>` set both.

This decision also revises docs/adr/0036-frames-render-one-after-another.md.
Under ADR 0036, about T bounds the tail of a frame. Now each render node's
own T bounds it, at most 60 s.

## Why

T sets how often a render node sends a partial film. So T also sets the
size of its blocks, which keep it busy about T. A short T keeps the
display, the checkpoint and a frame's tail close behind the render. A long
T spends less on films.

A user cannot know a good value. It depends on the link, the size of the
films and the number of render nodes. The user measures none of these.
Where the render node connected from was a guess at the link, and nothing
more. A loopback film of a large product costs the coordinator as much to
fold as a network one. A fast network costs as little as the loopback.

The coordinator's time is what films cost, and what T must keep in check.
One thread of the coordinator receives every render node's messages. It
folds each partial film's chunks into the product film, one partial film
at a time per product (include/umbra/coordinator/film_fold.h). While it
does, the other render nodes' requests and films wait.

## The rule

The coordinator measures each partial film's cost on its own clock. The
cost runs from the grant (`kFilmSend`) until the film is folded whole. So
it holds receiving the film and folding it. The time a film waits for its
grant, behind another film of its product, does not count. The coordinator
serves others meanwhile.

An exponential moving average smooths each render node's cost on each
product. The first film sets the average. The render node's cost per T, C,
sums its products' costs. The render node sends one film of each product
every T.

Take a budget f = 10% of the coordinator's time and N render nodes in the
run. Then T is the shortest T that keeps the films within the budget:

    T = N·C / f, clamped to [1 s, 60 s]

The 60 s maximum prevails over the budget. Beyond it, a frame's tail, the
display and the checkpoint fall too far behind the render. A render node
of 0.3 s films among 4 takes 12 s. A render node of films of a few
milliseconds stays at 1 s.

Every render node starts at 1 s, the T of its first block. Its first film
folded sets its T. The coordinator chooses T again when a film changes a
render node's cost. It chooses T for every render node when one joins or
leaves the run, which changes N. Nothing depends on where a render node
connected from.

## T travels with each block

`kRun` carries no T any more. Each `kBlock` carries the T its size was
computed with. The render node schedules its films by the T of the last
block it received, and by 1 s before its first. A T that changes during a
run needs no message of its own. The next block brings it, and the render
node asks for that block before its devices run out. A cluster runs one
build (docs/adr/0031-a-cluster-runs-one-build-of-umbra.md). So the field
changes the protocol without a new version.

## Seen, not set

A debug line reports each change of a render node's T, with its film cost,
N and the new T. Each frame's figures give, per render node, its mean T
over the frame and its mean film cost (`film_interval_seconds`,
`film_seconds`).

The 60 s maximum may prevail over the budget. Then the run ends with the
`film-interval` hint (docs/adr/0025-a-run-ends-with-measured-hints.md).
The hint says whether receiving the films or folding them took most of
their cost. Its remedy depends on the run:

- For a run of several frames, a render farm: its frames split across
  machines or smaller clusters with `--frames=A..B`.
- For a run of one frame, fewer render nodes: as many as keep the films
  within the budget.

## Considered options

- **Keep `--film-interval`, with better defaults.** A default fits one
  cluster. The user still has no way to know whether it fits theirs.
- **T from the link's bandwidth, probed or measured per byte.** The link
  is one part of a film's cost. Folding is the other, and it is the
  coordinator's alone. The time a film takes on the coordinator holds
  both, with nothing to probe.
- **A budget of the network rather than of the coordinator.** Every render
  node has its own link, but they share the coordinator. The coordinator
  is what one more render node's films slow down.
- **Each render node's T from the sum of every render node's costs.** It
  would charge a fast render node for a slow one's films. The rule instead
  charges each render node its own cost N times. That keeps the rule per
  render node. It also keeps the total within the budget when the render
  nodes are alike, as a cluster's are.
- **A message to change T.** A block already goes to each render node more
  often than T changes. The block carries what its size was computed from.

## Consequences

- `--film-interval` is gone. `umbra render` refuses it as an unknown
  option, with exit status 2.
- A render node whose films are cheap sends them every second, on the
  loopback and on a fast network alike. Some render nodes send them less
  often, up to every minute: one whose films are dear, or one of a large
  cluster.
- A large cluster's tail of a frame, display and checkpoint fall further
  behind the render than a small one's. They fall behind by as much as its
  films cost.
- A coordinator whose films overrun the budget even at 60 s says so at the
  end of the run. It also says what to do.
