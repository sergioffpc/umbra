# pass

How the devices share the work of a render product. A product's image is cut
into image tiles, squares of 16 × 16 pixels. The devices take zones, runs of
image tiles, render each image tile through all its sample passes, and come back
for more. So a fast device renders more of them than a slow one, and all end at
about the same time
([ADR 0094](../../../docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md)).

## From the counter to the image

The image tiles of a product are counted on the coordinator node, the process
that directs the render. The devices that render them are on the render nodes,
which are other processes. An image tile goes this way:

1. The coordinator node's ledger gives a render node a zone of the image with
   every pass left of its image tiles, and writes down who holds them
   (`PassLedger`). A zone holds at most the image tiles that the render node
   renders in its film interval, by its rate, and at most its share by rate
   of what is left (`ShareByRate`), on CPU devices and on GPUs alike.
2. The render node's feed holds the zone (`ZoneFeed`).
3. A device takes a smaller zone of it (`ImageTileCounter::TakeZone`). A CPU
   device takes as many image tiles as its share by rate says (`ZoneSize`), and
   its threads render each image tile of the zone through all its passes. A
   GPU takes at most `kGpuZoneImageTiles` image tiles, and renders every pixel
   of its zone at once, 16 passes at a time. Both count the passes of image
   tiles they render (`ImageTileCounter::Rendered`).
4. The render node merges what its devices rendered into a partial film, and
   sends it (`PartialFilms`).
5. The coordinator node folds the partial film into the image. The ledger
   writes down that the passes are safe. If the render node is lost before
   that, its passes go to another.

Tests and benchmarks render without a coordinator node. Their devices take
zones of the image straight from a `ImageTileCounter`.

A pass computes the same values on any device. So none of this changes the
image, only who renders what.

## The module

The devices take their zones through this module. `service`, of the network,
holds a render node's feeds. `run`, of the coordinator, holds the ledgers. The
module depends on `core`, `quantity`, `identity`, `diagnostic`, `machine`,
`product` and `film`.

Public headers (`include/umbra/contract/pass/`):

- `image_tile_counter.h`: `ImageTileCounter`, the counter that every device takes a
  product's zones from.
  - `TakeZone` and `TryTakeZone` give a CPU device or a GPU its next zone,
    of the first zone at hand, no larger than the `ZoneLimit` it asks with.
    Without a feed, the counter cuts the image into zones itself: a CPU device
    asks for its share, and a GPU for `kGpuZoneImageTiles` image tiles.
  - `Stop` ends the product early, for instance when a device fails.
    `IsStopping` also says when the feed stopped, so that a CPU thread gives
    its image tile back at the end of its step.
  - `Lose` says how many passes a failed device lost in each zone: the last
    ones of those image tiles. A feed that can take them back (`CanTakeBack`)
    sends them to the coordinator node. A GPU that fails
    may then sit out the rest of the run, while the other devices render on.
- `share_by_rate.h`: `ShareByRate`, how much of the work left a taker takes
  next. A taker is a device of a render node, or a render node of a run. The
  faster takes more, and the slower takes less: a taker takes half of its part
  by its rate among the rates of all the takers, and one image tile at least.
  `ZoneSize` and the coordinator's `FramePasses` both size their zones by it.
  The file also holds `WorkRate`, a taker's rate in passes of image tiles per
  second, and `WorkIn`, the work of a rate in a time. This file owns the share
  by rate, and what the tail of a product is
  ([ADR 0094](../../../docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md)).
- `zone_size.h`: `ZoneSize`, how many image tiles a CPU device's next zone
  takes: its share by rate of the work at hand. The first zone of a run,
  before the device has a time, holds an image tile for each of its threads,
  and so does its first zone of a product that other devices are still to
  join. The file also keeps the smoothed average of the device's time.
- `takers.h`: `Takers`, the devices that take a product's zones now, and the
  time per pass of an image tile that each shows the others without a lock.
  This file owns the seats of a product.
- `pass_feed.h`: `PassFeed`, where a render node's devices take their zones,
  and `FeedIdle`, what a device does before it waits for one. It owns
  `TakenZone`, a zone with the passes that its image tiles hold, and the steps
  of 16 passes in which a device renders a zone (`kStepPasses`, `StepEnd`).
- `zone_feed.h`: `ZoneFeed`, the feed that holds the zones that the
  coordinator node hands a render node; and `FeedBoard`, which tells a device
  that finds its feed empty whether another feed of the frame holds work. This
  file says how the zones reach a render node's devices.
- `learning.h`: the learning phase of a guided frame, in which a render node
  traces small images before the frame renders. It holds `LightSample`, what a
  path keeps of the light at each bounce, from which the coordinator node
  trains the guiding field; `LearningImage` and `LearningPass`, the small image
  of a round and its passes; and `FrameGuidance`, which a device's thread asks
  what to do next (`GuidanceStep`) between its commit and the frame's first
  product. This file owns the learning phase and the light sample.
- `pass_ledger.h`: `PassLedger`, where each pass of each zone of a product
  frame is: not handed out, held by a render node, returned, or folded. It
  counts the passes of each image tile in each place. Passes that a device
  lost return once no render node holds earlier passes of those image tiles.
- `product_passes.h`: `PartialFilms`, which merges the devices' films into the
  partial films that a render node sends, and `ProductPasses`, through which a
  render gets its feeds and sends its films. This file owns what a partial film
  is.
- `batch_log.h`: `BatchLog`, what a device did for a product: one batch for
  each render of it, with its passes and time, its waits, the rays it traced and the samples it
  dropped. The frame's statistics and `BM_Render` read it.
- `ray_counts.h`: `RayCounts`, the rays a device traced, by kind: camera,
  bounce and shadow rays.

The tests are in `tests/contract/pass/`.
