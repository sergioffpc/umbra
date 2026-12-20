# pass

The `pass` module holds how the sample passes of a render product are
handed out, and where each pass is. A sample pass is one sample of every
pixel of the data window
(`docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md`).

On one machine, every device takes its batches of passes from one counter.
Across machines, the coordinator node's ledger hands each render node blocks
of passes, and the render node's feeds hand them to its devices. A pass is
the same computation on any device. So a block changes where a pass
renders, not what it computes.

The module depends on `core`, `quantity`, `identity`, `diagnostic`,
`machine`, `product` and `film`. The devices take their batches through it.
`service` holds a render node's feeds, and `run` holds the coordinator
node's ledgers.

Public headers (`include/umbra/contract/pass/`):

- `pass_counter.h`: `PassCounter`, the counter every device takes a
  product's sample passes from, in batches. The last batch stops at the
  samples per pixel.
  - `PassCounter::ForEachBatch` is the loop every device takes its batches
    with. It times each batch and sizes the next one from that time. It
    counts each batch in the product's progress phase and in the device's
    `BatchLog`.
  - The counter takes no lock. A device that finds every pass taken is done.
  - `Stop` ends the product early, as a device's failure does.
  - A `PassFeed` (`pass_feed.h`) can stand between the counter and the
    devices. A counter made over a feed hands out the feed's passes instead
    of its own. A render node feeds its devices the blocks of passes it
    receives this way (`blocks.h`).
  - A counter made from the passes a checkpoint holds hands out only the
    other passes.
  - Before a feed waits for passes, the device hands its device film over
    (`FeedIdle`, `FilmHandOff::BeforeWait`). On a render node, the passes
    the device rendered then leave while it waits.
  - A device that fails tells the counter the passes it lost (`Lose`,
    `FilmHandOff::Lost`). A feed that can take them back (`CanTakeBack`)
    sends them to the coordinator node. A GPU whose passes go back sits the
    run out, and the render goes on.
- `pass_feed.h`: `PassFeed`, where a render node's devices take their
  passes in place of the counter's own, and `FeedIdle`, what a device does
  before its feed waits.
- `batch_size.h`: `BatchSize`, how many passes a device's next batch takes.
  Each device keeps one for the whole run. A batch lasts about
  `kBatchTarget`, 100 ms. The run's first batch is one pass. Each later
  batch is the target over the device's time per pass: its time per
  sample, smoothed over its batches, times the product's pixels. A batch
  takes no more than the device's share of the passes left while other
  devices take from them. The share follows the device's rate once every
  device shows a time, and is one part in 2D before
  (`docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md`).
  Nor does it take more than the device finishes before the others finish
  the rest, which may be none
  (`docs/adr/0078-a-slower-device-leaves-a-products-tail-to-the-faster-ones.md`).
- `other_devices.h`: `OtherDevices`, what a device sees of the others'
  times: their summed rate, the fastest, and the time they need for k
  passes. That time counts whole passes, after the batches the others
  render.
- `takers.h`: `Takers`, the devices that take a product's passes now, and
  the time per pass each shows the others, and when its batch ends,
  lock-free. A device the limit
  gives no pass steps aside: it leaves a counter of its own, and waits on a
  feed (`PassFeed::AwaitChange`). The last device that takes never steps
  aside. A device that starts a product before every device the counter
  expects has joined (`ExpectDevices`) takes one pass first.
- `idle_call.h`: `IdleCall`, what the loop has a device do before its feed
  waits: hand its film over, and time the wait.
- `batch_log.h`: `BatchLog`, a device's record of the batches it renders of
  a product. It records each batch's first pass, passes and time, for the
  trace that the render pass writes after the render. It also sums their
  counts and times, and the samples the device dropped as not finite, for
  the frame's figures. It sums the rays the device traced too, for
  `BM_Render`.
- `ray_counts.h`: `RayCounts`, the rays a device traced, by kind: camera,
  bounce and shadow rays. Each device counts them per batch, and adds them
  to its `BatchLog`.
- `product_passes.h`: where a frame's render products take their passes when
  another machine hands the passes out, as on a render node.
  `ProductPasses` gives each product's feed of passes, and receives its
  device films. `PartialFilms` merges the device films that a render node's
  devices hand over into the render node's partial films. Each device hands
  its film over by swap and zero.
- `blocks.h`: the blocks of passes. The coordinator node cuts each block
  from a product's counter, sized to the render node's T
  (`docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md`).
  - `BlockFeed`: how a render node hands the passes of its blocks to its
    devices, and stops handing them out when the render node leaves.
  - `FeedBoard`: the passes each feed of a frame holds. It tells a device
    whose feed holds nothing whether another feed holds passes.
- `pass_ledger.h`: `PassLedger`, where each pass of a product frame is. A
  pass is in one of four places:
  - In the counter, handed to no render node.
  - Held by the render node it is handed to, until a film of it folds. A
    film begins to fold only when its render node holds every pass it
    names (`IsHolding`).
  - Returned by a render node lost or gone, or by one whose failed GPU
    lost them. The next block takes returned passes first.
  - Folded. A resumed product frame starts with its checkpoint's passes
    folded.

The tests are in `tests/contract/pass/`.
