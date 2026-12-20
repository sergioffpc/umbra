# A slower device leaves a product's tail to the faster ones

This decision revises
docs/adr/0071-cpu-and-gpu-devices-run-their-own-execution-strategy.md. Under
ADR 0071, a device's batch is the least of two limits: about 100 ms of its
passes, and one part in 2D of the passes at hand. Each device measures its
time per pass anew for each product, from a first batch of one pass. A batch
now has a third limit: the device must finish it before the other devices
finish the rest. The time a device measures lasts the whole run.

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

## The decision

1. **A device takes a batch only if it finishes it in time.** A device of
   time per pass t takes a batch of b passes only when

   ```text
   b · t ≤ (L − b) / R
   ```

   L is the passes left to take, and R is the rate of the other devices,
   in passes per second, summed. A device takes the largest b that meets
   this, within the other two limits. A device alone, or with no other
   device taking from the counter, has no such limit.
2. **The limit counts the devices of one machine and the passes at hand.**
   The other devices are those taking from the same `PassCounter` at that
   moment. A device that left the counter, or sat the run out, is not one.
   Each device publishes its measured time per pass in the counter, as an
   atomic. L is what the counter gives as left: the product's passes left on
   a counter of its own, and the passes of the blocks at hand on a render
   node's feed. Across machines, the coordinator sizes each render node's
   blocks by its rate (docs/adr/0040-the-coordinator-chooses-each-render-nodes-t.md).
   The protocol does not change.
3. **A device's time lasts the run.** A device keeps its time per sample,
   one pass of one pixel, from one product to the next, and from one frame
   to the next. A product's time per pass is that time times its pixels.
   The moving average of ADR 0071 updates it after each batch. Only the
   device's first batch of the run is one pass, before it has measured
   anything.
4. **A batch refused is no pass at hand.** When the limit gives no pass, the
   device does as when its feed is empty. It hands its film over, and
   renders another product, or waits for the next block. It looks again
   when a block comes. On a counter without a feed, the device leaves the
   product, as when the counter is empty. Passes that a failing device loses
   come back in new blocks (ADR 0071), and the device that refused sees them
   again.
5. **The limits of ADR 0071 stay.** A batch is the least of 100 ms of the
   device's passes, one part in 2D of the passes at hand, and the passes it
   finishes in time. The pull of
   docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md stays
   the balancer.

## Rejected

- **A small product renders on its fastest device alone.** This needs a
  threshold of what is small, and which device is fastest, before any
  measure. The threshold differs between scenes and between machines.
- **The coordinator sends how many passes the product has left.** The rule
  would then see the product's real end, not the block's. That changes the
  protocol, and helps only the last block of a product.
- **A share of the passes weighed by each device's speed.** The limit of
  rule 1 already keeps a slower device from taking too much near the end.
  Earlier in the product, the passes left keep every device busy.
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
- `BM_Render` measures a counter of its own. A render goes through blocks
  and feeds. So the change is measured on both: `BM_Render` and
  `BM_PassTail`, and `umbra render` of a small product with both devices and
  with the GPU alone.
