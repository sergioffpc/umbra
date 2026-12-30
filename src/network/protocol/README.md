# protocol

What a coordinator node and its render nodes say to each other. The coordinator
node directs a render, and the render nodes do the rendering. They are separate
processes, often on different machines, and one connection links each render
node to the coordinator node. This module holds three things:

- the messages that cross the connection, and their order;
- how each message becomes bytes, and is read back;
- how each end finds out that the other is gone.

The connection itself belongs to `transport`. Both ends of it use this module:
the render node in `service`, and the coordinator node in `run`. No scene
crosses. Each render node opens the scene's files itself, renders the passes it
is handed, and sends back the image in parts
([ADR 0035](../../../docs/adr/0035-only-the-render-node-renders.md),
[ADR 0037](../../../docs/adr/0037-render-nodes-are-reached-over-one-tcp-connection.md)).

## The way of a message

1. One end fills a struct, such as `HandedZone`, and calls `Send`.
2. `WireWriter` writes the members one after another, each at a fixed size.
3. `transport` sends the bytes, with the message's kind and length before them.
4. The other end receives the kind and the bytes, and calls the reader of that
   kind, such as `ReadHandedZone`.
5. `WireReader` reads the members in the same order. A message that is cut
   short, has bytes left over, or holds a value that makes no sense is refused.

The bytes do not depend on how a compiler lays out a struct. So the two ends may
be machines of different kinds, amd64 and arm64. A message read from the wire is
written again as the same bytes. The protocol has no version of its own, since
all machines of a cluster run one build of umbra
([ADR 0057](../../../docs/adr/0057-the-protocol-has-no-version-of-its-own.md)).

## The module

The module depends on these modules:

- `transport`, of `network`;
- `film`, `pass`, `product`, `metric` and `stage_identity`, of `contract`;
- `core`, `quantity`, `identity`, `machine` and `math`, of `base`.

It holds no Hydra, and includes nothing of `render` or `device`.

Public headers (`include/umbra/network/protocol/`):

- `protocol.h`: the messages, one struct each, with their `Send` and their
  reader. This file owns the order of the messages, and the film grant.
  - The messages of joining: the run (`kRun`), the render node that is ready,
    with its devices, its stage identity and the time its GPUs took to compile
    their programs (`kReady`), and the acceptance or the refusal.
  - The messages of a frame: the frame's announcement, each device's commit
    with the bytes it holds by kind and the bytes of the frame's changes, the
    requests and the zones that answer them (`kZoneRequest`, `kZone`), and
    the partial films with their grants. A zone goes as its first and end image
    tile and its count of passes, and an empty zone says that the product frame
    has no pass left to hand out. A render node also says how many passes a
    failed GPU lost in each zone (`kPassesLost`), so that the coordinator node
    hands them out again.
  - A render node's heartbeat, which also carries its progress, its devices'
    live figures, its waits for files, and since when its GPUs compile, while
    they do
    ([ADR 0077](../../../docs/adr/0077-a-hello-names-the-render-nodes-host.md)).
  - A render node's figures of a frame (`kFigures`).
  - A render node's leave (`kBye`). Its `LeaveCause` says whether the render
    node was asked to leave, has a problem and cannot go on, or is not of the
    run's kind of device. The coordinator node warns of every leave for a
    problem.
- `product_view.h`: `ProductView`, how a product's camera saw a frame, which a
  render node's commit carries so that the product's file records it.
- `film_sender.h`: `FilmSender`, which sends a partial film a message at a
  time, a header and then chunks, so that other messages go in between. The
  chunks carry the pixels of the image tiles of the film's zones, and no other
  (`include/umbra/contract/film/zone_pixels.h`). So a film's bytes follow what
  its render node rendered, not the size of the image.
- `learning_messages.h`: the messages of a guided frame's learning phase
  (`include/umbra/contract/pass/learning.h`). The coordinator node asks its own
  render node for a round (`kLearn`); the render node sends the round's light
  samples (`kSamples`); and the coordinator node sends a field, for the next
  round or for the render (`kField`). In a run with a display, the render node
  also sends each camera's small image after each round (`kSmallImage`).
  Samples, fields and small images cross in chunks of at most 256 KiB, by the
  chunked transfer of `chunks.h`. `FieldAssembly` and `SmallImageAssembly` put
  a field and a small image back together. A render node marks itself as the
  coordinator node's own in its `kReady` (`NodeOrigin`), and a frame's
  announcement says whether it is guided.
- `chunks.h`: the chunked transfer. This file owns it: a long array crosses as
  small messages, each one a sign of life, and is put back together at the
  other end.
  - `CutIntoChunks` cuts an array into chunks of at most a number of elements,
    and marks the last one (`ChunkPart`).
  - `Assembly` adds the chunks up again. It refuses a chunk of another array,
    and an array that grows past the most elements that it may hold.
- `named_figures.h`: `NamedFiguresOf`, which names the live figures of a
  heartbeat by the devices of the render node's `kReady`, for the board of
  live figures.
- `liveness.h`: how each end knows that the other is still there. This file owns
  the heartbeat.
  - `kHeartbeatInterval` and `kSilence`: how often each end sends a heartbeat,
    and how long a silence may last before the other end is lost.
  - `SilenceWatch`: how long one end has heard nothing from the other.
  - `ProgressWatch`: how long a send has not moved.
  - `Clock` and `SteadyClock`: where both read the time, so that a test can give
    a clock of its own.
- `render_node_figures.h`: `RenderNodeFigures`, what a render node measured of
  one frame. The figures hold:
  - the load, with the first frame;
  - the sync, which ran while the frame before rendered;
  - the commit;
  - each device's fit and commit, its held bytes by kind, its passes and render
    per product frame, and its time waiting for work;
  - the film wait;
  - the memory of the process, the state of the machine, and the file system of
    the scene.

Private headers (`src/network/protocol/`):

- `wire.h`: `WireWriter` and `WireReader`. This file owns the wire format, which
  says how numbers, strings, arrays, optionals and durations become bytes.
- `figures_wire.h`: writes and reads the figures of a frame, for the two
  messages that carry them, and the bytes by kind that a commit carries.
- `message_wire.h`: what the readers of every message share: reading a payload
  whole, and writing a product frame and zone passes.

The tests are in `tests/network/protocol/`.
