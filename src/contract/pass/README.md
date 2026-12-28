# pass

How the devices share the work of a render product. A product's samples are cut
into sample passes, and a pass is one sample of every pixel. The devices take
passes a few at a time, render them, and come back for more. So a fast device
renders more of them than a slow one, and all end at about the same time
([ADR 0021](../../../docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md)).

## From the counter to the image

The passes of a product are counted on the coordinator node, the process that
directs the render. The devices that render them are on the render nodes, which
are other processes. A pass goes this way:

1. The coordinator node's ledger gives a render node a block: a zone of the
   image and a range of passes, and writes down who holds them
   (`PassLedger`). In a run on CPU devices, a zone holds the image tiles that
   the render node renders in its share of the time, by its rate, and its block
   holds every pass left of them. In a run on GPUs, a zone is 256 image tiles,
   and a block holds the passes of it that the render node renders in a film
   interval.
2. The render node's feed holds the block (`BlockFeed`).
3. A device takes a zone of the block (`PassCounter::TakeBlock`). A CPU device
   takes as many image tiles as its own share says (`ZoneSize`), and its
   threads render each image tile of the zone through the block's passes. A
   GPU takes the whole zone, and renders every pixel of it at once, 16 passes
   at a time. Both count the passes of image tiles they render
   (`PassCounter::Rendered`).
4. The render node merges what its devices rendered into a partial film, and
   sends it (`PartialFilms`).
5. The coordinator node folds the partial film into the image. The ledger
   writes down that the passes are safe. If the render node is lost before
   that, its passes go to another.

Tests and benchmarks render without a coordinator node. Their devices take the
batches, or zones of the image, straight from a `PassCounter`.

A pass computes the same values on any device. So none of this changes the
image, only who renders what.

## The module

The devices take their zones, or their batches, through this module. `service`, of the network,
holds a render node's feeds. `run`, of the coordinator, holds the ledgers. The
module depends on `core`, `quantity`, `identity`, `diagnostic`, `machine`,
`product` and `film`.

Public headers (`include/umbra/contract/pass/`):

- `pass_counter.h`: `PassCounter`, the counter that every device takes a
  product's passes from. This file owns what a sample pass is.
  - `ForEachBatch` is the loop of a device that takes batches of passes of the
    whole image. It takes a batch, has it rendered and times it, and sizes the
    next one from that time.
  - `TakeBlock` and `TryTakeBlock` give a CPU device or a GPU its next zone,
    of the first block at hand, no larger than the `ZoneLimit` it asks with.
    Without a feed, the counter cuts the image into zones itself: a CPU device
    asks for its share, and a GPU for `kGpuZoneImageTiles` image tiles.
  - `Stop` ends the product early, for instance when a device fails.
    `IsStopping` also says when the feed stopped, so that a CPU thread gives
    its image tile back at the end of its step.
  - A counter made from a checkpoint hands out only the passes that the
    checkpoint lacks.
  - `Lose` says which passes a failed device lost. A feed that can take them
    back (`CanTakeBack`) sends them to the coordinator node. A GPU that fails
    may then sit out the rest of the run, while the other devices render on.
- `batch_size.h`: `BatchSize`, how many passes a device's next batch takes.
  This file owns the rule, and what the tail of a product is. A batch is the
  least of three numbers:
  - the passes that the device renders in 100 ms;
  - the device's share of the passes left, by its speed;
  - the passes that it finishes before the other devices finish the rest
    ([ADR 0078](../../../docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md)).
- `zone_size.h`: `ZoneSize`, how many image tiles a CPU device's next zone
  takes. This file owns the rule. A zone is the least of two amounts of work:
  - the device's share of the work at hand, by its speed: the image tiles it
    renders in the time the devices take together, halved until every device
    has a time;
  - the work that it finishes before the other devices finish the rest
    ([ADR 0078](../../../docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md)).
  The first zone of a run, before the device has a time, holds an image tile
  for each of its threads.
- `takers.h`: `Takers`, the devices that take a product's passes now, and the
  times they show each other without a lock. This file owns how a slow device
  steps aside, and why the last one never does.
- `other_devices.h`: `OtherDevices`, what a device computes from the others'
  times: how fast they are together, and whether they finish some passes before
  a given time.
- `pass_feed.h`: `PassFeed`, where a render node's devices take their passes,
  and `FeedIdle`, what a device does before it waits for some. It owns
  `Block`, a zone and a range of passes, and the steps of 16 passes in which a
  device renders a block (`kStepPasses`, `StepEnd`).
- `idle_call.h`: `IdleCall`, the `FeedIdle` of the loop. It hands the device's
  film over, and times the wait.
- `blocks.h`: `BlockFeed`, the feed
  that holds a render node's blocks of passes; and `FeedBoard`, which tells a
  device that finds its feed empty whether another feed of the frame holds
  passes. This file owns what a block is.
- `pass_ledger.h`: `PassLedger`, where each pass of each zone of a product
  frame is: not handed out, held by a render node, returned, or folded.
- `product_passes.h`: `PartialFilms`, which merges the devices' films into the
  partial films that a render node sends, and `ProductPasses`, through which a
  render gets its feeds and sends its films. This file owns what a partial film
  is.
- `batch_log.h`: `BatchLog`, what a device did for a product: its batches,
  their passes and times, its waits, the rays it traced and the samples it
  dropped. The frame's statistics and `BM_Render` read it.
- `ray_counts.h`: `RayCounts`, the rays a device traced, by kind: camera,
  bounce and shadow rays.

The tests are in `tests/contract/pass/`.
