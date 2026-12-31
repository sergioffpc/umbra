# A slower device leaves a product's tail to the faster ones

Superseded by
docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md. The share by
rate that this record decides sizes a zone of image tiles there, halved,
between the devices of a render node and between the render nodes of a run.
The limit on the tail that this record decides, under which a slower device
steps aside, is not kept: ADR 0094 lists it among the options that it rejects.
The case that this record measured, a CPU device beside a GPU, is a run that
docs/adr/0096-a-run-uses-one-kind-of-device.md forbids.

Revised by
docs/adr/0088-an-image-tile-renders-all-its-passes-in-one-go.md: the limits count
image tiles in place of passes.

This decision revises
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md.
Under ADR 0071, a device's batch is the lesser of two limits. One is about
100 ms of its passes. The other is one part in 2D of the passes at hand.
Each device measures its time per pass anew for each product, from a
first batch of one pass. Three things change:

- A batch has a third limit: the device must finish it before the other
  devices finish the rest.
- The share of the passes at hand follows each device's rate, once every
  device shows a time.
- The time a device measures lasts the whole run.

## Why

`BM_Render/combined` (#877) renders a 512² product of 16 passes on the GPU
and the CPU at once. It is slower than the GPU alone: 16.8 ms against
11.6 ms on the plane, 30.7 ms against 15.7 ms on the cloud. The GPU renders
a pass of the cloud in about 1 ms, and the CPU in about 10 ms.

- The CPU's first batch is one pass, taken before it has measured anything.
  It lasts about 10 ms. The GPU would render the whole product in 16 ms.
- Later, the share of one part in 2D still lets the CPU take two or three
  passes, about 25 ms, when the GPU needs 5 ms for what is left.

A product ends with its last pass. So the slowest device's last batch sets
the product's time, and the GPU waits for it. At 1080p and 256 passes, the
same CPU adds 9 to 15% to the GPU. A product of that size leaves enough
passes for both until near its end.

A first build of this decision limited the slower device alone. That build
measured two more causes:

- The share of one part in 2D split the GPU's batches into 4, 3, 2 and 6
  passes while the CPU rendered its one pass. Combined stayed 7 to 14%
  slower than the GPU alone at 512² and 16 passes.
- The limit read the others' time for k passes as k/R, from their summed
  rate R. That is too soon near the end, where k is small. Two devices
  never split one pass, and a device busy with a batch starts no pass
  before it ends. So every device but the fastest refused the last passes,
  and the fastest rendered them one by one, alone. `BM_PassTail` measured
  wall times up to 50% longer, with 16 and 64 devices.

## The decision

1. **A device takes a batch only if it finishes it in time.** A device of
   time per pass t takes a batch of b passes only when

   ```text
   b · t ≤ E(L − b)
   ```

   L is the passes left to take. E(k) is the time the other devices need
   to end the batches they render, then k more passes. Other device j ends
   its batch in e_j, then a pass every t_j. Its m-th pass ends at
   e_j + m·t_j. So E(k) is the k-th smallest of all those ends, and at least
   the last e_j. A device takes the largest b that meets this, within the
   other two limits.

   E(k) is exact for whole passes and known times. A rate sees k passes done
   in k/R. That is the limit of E(k) for k large, and too soon for k small.
   The k-th smallest time per pass of the others is right only while each
   other device takes at most one of the k passes, and is idle now.

   Three cases have no limit:

   - A device alone, or with no other device that shows a time.
   - The fastest device, whose t is at most each other device's. Read
     literally, the rule refuses the last pass on every device: with b = L,
     E(0) is the others' last e_j, which is 0 once they are idle. No device
     takes the last pass sooner than the fastest.
   - The last device that takes. A device that refuses steps aside only
     while another device still takes. A compare-and-swap on the count of
     devices that take decides it. So some device always takes the passes
     left.
2. **The limit counts the devices of one machine and the passes at hand.**
   The other devices are those taking from the same `PassCounter` at that
   moment. A device that left the counter, sat the run out, or stepped
   aside, is not one. Each device shows the others two things, through
   lock-free atomics in the counter: its measured time per pass, and when
   the batch it renders should end. L is what the counter gives as left:
   the product's passes left on a counter of its own, and the passes of
   the blocks at hand on a render node's feed. Across machines, the
   coordinator sizes each render node's blocks by its rate
   (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md). The
   protocol does not change.
3. **A device's time lasts the run.** A device keeps its time per sample,
   one pass of one pixel, from one product to the next, and from one frame
   to the next. A product's time per pass is that time times its pixels.
   The moving average of ADR 0071 updates it after each batch. Only the
   device's first batch of the run is one pass, before it has measured
   anything.

   The render pass tells each counter how many devices take from it. A
   device may start a product before every one of them has joined. It then
   cannot tell how fast the rest will go, so its first batch of the product
   is one pass. Without this, a CPU that started first took all 16 passes
   of a 512² product.
4. **A batch refused is no pass at hand.** When the limit gives no pass, the
   device does as when its feed is empty. It hands its film over, and
   renders another product, or waits. It looks again when a block comes,
   the passes held run out, or the devices that take change. On a counter
   without a feed, the device leaves the product, as when the counter is
   empty. Passes that a failing device loses come back in new blocks
   (ADR 0071), and the device that refused sees them again.
5. **The share follows the rates.** While D devices take, a batch is at
   most the device's part of the passes at hand, by its rate r = 1/t
   beside the others' summed rate R:

   ```text
   share = ⌈L · r / (r + R)⌉
   ```

   Two devices of one speed take half each, and a GPU beside a much slower
   CPU takes nearly all. Until every device that takes shows a time, the
   share stays one part in 2D. A batch is the least of 100 ms of the
   device's passes, its share, and the passes it finishes in time. The pull
   of docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md
   stays the balancer.

## Measured

Release builds, medians of 5 interleaved rounds, each started with the
1-minute load under 4. The first build limited the slower device alone,
with the share of one part in 2D and the others' time as k/R. The second
added the share by rate and the time in whole passes.

| Case | GPU alone | First build | Second build |
|---|---|---|---|
| `BM_Render` plane, 512², 16 passes | 11.8 ms | 12.8 ms | 12.8 ms |
| `BM_Render` cloud, 512², 16 passes | 16.2 ms | 18.3 ms | 18.5 ms |
| `BM_Render` plane, 1080p, 256 passes | 1407 ms | 1220 ms | 1230 ms |
| `BM_Render` cloud, 1080p, 256 passes | 1797 ms | 1678 ms | 1685 ms |
| `umbra render` Cornell box, 512², 16 spp | 278 ms | 301 ms | 298 ms |

Before this decision, combined took 16.8 ms on the plane and 30.7 ms on
the cloud at 512² and 16 passes. Both builds hold the CPU to 3 or 4 passes
of that product. Most of the gap left on `umbra render` goes with the CPU's
film as it is handed over and sent (#1120).

`BM_PassTail`, 256 passes of 1 ms, adaptive batches, occupancy:

| Devices | First build | Second build |
|---|---|---|
| 2 | 0.93 | 0.95 |
| 4 | 0.95 | 0.98 |
| 16 | 0.83 | 0.94 |
| 64 | 0.46 | 0.84 |

With 64 devices, the wall time drops from 3.6 ms to 2.1 ms. With 4 devices
and 16 passes of 20 ms, it drops from 40 ms to 35 ms. No case is slower.

## Rejected

- **A small product renders on its fastest device alone.** This needs a
  threshold of what is small, and which device is fastest, before any
  measure. The threshold differs between scenes and between machines.
- **The coordinator sends how many passes the product has left.** The rule
  would then see the product's real end, not the block's. That changes the
  protocol, and helps only the last block of a product.
- **The others' time as their summed rate, (L − b)/R.** It sees a few
  passes done sooner than whole passes allow. See Why.
- **The share of one part in 2D once the devices show their times.** It
  ignores their speeds, and splits a fast device's batches while a slow
  one renders.
- **A fixed number of last passes left to the fastest device.** The number
  would be one more threshold that depends on the scene and the machine.

## Consequences

- A slower device takes fewer passes of a small product, or none. On a
  render node, blocks of few passes make it refuse more often. Its threads
  then render the next product, or the next frame's sync.
- The tail of a product shrinks to about the faster devices' last batch.
- A device's first product of a frame starts from the time it measured on
  the frame before. A change of scene between frames costs one batch sized
  from the old time.
- The moving average weighs a batch of one pass as much as a batch of a
  hundred. A product's last batches are small, and their fixed costs
  inflate the time a device carries into the next product.
- `BM_Render` measures a counter of its own. A render goes through blocks
  and feeds. So the change is measured on both: `BM_Render` and
  `BM_PassTail`, and `umbra render` of a small product with both devices and
  with the GPU alone.
