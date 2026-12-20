# film

The `film` module holds the film of a render product. It holds the film's
layout, its running mean and the passes it holds. It also holds how two
films of one product become one. Every film of a product has one layout:

- the device film, which a device renders into;
- the partial film, which a render node merges from its devices' films;
- the product film, which the coordinator node folds the partial films
  into.

So the devices, a render node and the coordinator node agree plane for
plane (`docs/adr/0021-frames-render-in-sample-passes-from-one-counter.md`,
`docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md`).

The module depends on `core`, `quantity`, `identity`, `math` and `product`.
The devices and
the render backend render into its layout. A render node sends its partial films
through `protocol`. `run` folds them into the product films, and `checkpoint`
keeps them.

Public headers (`include/umbra/contract/film/`):

- `film_layout.h`: the film every device renders a product into, and that
  the host merges. It is single-source.
  - `PlanFilm` lays out the planes into a `FilmLayout` of fixed capacity,
    which a GPU reads as plain data. The count plane, each pixel's samples,
    comes first. One float32 plane per render var follows, as the var's
    render buffer. A film holds at most `kMaxFilmPlanes` planes.
  - `PixelIndexOf` finds a pixel in a plane and in its render buffer.
  - Each var's plane holds the running mean of the device's samples.
    `UpdateMean` updates it by a batch of passes, weighted by the batch's
    samples. `PassBatch` is such a batch, and `PassCounts` its counts.

  How a device takes its samples into the film is owned by
  `include/umbra/render/backend/pixel/accumulation.h`.
- `pass_ranges.h`: `PassRanges`, the passes a film holds, as sorted,
  disjoint ranges. A checkpoint keeps them with each film.
- `host_film.h`: the device film in host memory, `HostFilm`, and the merge
  of device films.
  - A device hands its device film, with the ranges of passes it holds, to a
    `HostFilm` through a `FilmHandOff`. It does so after its last batch. It
    also does so after a batch when a render node's partial film raises a
    `CopyRequest` (`include/umbra/contract/product/film_schedule.h`).
  - A `HostFilm` keeps the count of the passes it holds beside its lock. A
    thread reads the count without waiting for a hand-over.
  - `TakeFilms` merges the device films, in the devices' order, into the
    render buffers and a count plane. Each pixel is the mean of the films'
    means, weighted by their counts of the pixel. Each plane folds as its
    fold kind says (`FoldPixels`). The ranges of the passes merge too.
  - `MergeFilm` merges one film into render buffers that already hold a
    merge of others. It is the step that `TakeFilms` repeats.
  - On a render node, a `FilmSchedule` in the frame parameters makes the
    hand-off swap and zero. When a partial film is due, the device hands its
    device film over and restarts it at zero passes. `HostFilm::Add` adds
    each hand-over to what the host holds. `TakeFilms` empties it as it
    merges it.
  - From frame to frame, a `HostFilm` gives its memory up as its product
    frame ends (`Release`), and one of the next frame of the product takes
    it before its first hand-over (`Reuse`). It then holds no pass. So the
    next frame's first hand-over neither allocates nor faults its pages in.
- `film_carry.h`: `FilmCarry`, which pairs a product frame that ends with
  the next frame of the product on a render node. The next frame usually
  begins while the frame before renders, since a render node syncs one
  ahead. The memory passes once the frame before has sent its last partial
  film. A product that the next frame lacks frees its memory.
- `product_film.h`: `ProductFilm`, the product film.
  - It holds two buffers of a product, reserved at the start of the run for
    the product's largest frame.
  - Each partial film folds into it chunk by chunk, from the current buffer
    into the second. The two swap at the fold's end. A resumed product film
    starts from its checkpoint's film.
  - A film cut short is discarded with the second buffer, and gives back its
    passes.
  - It grants one render node at a time the right to send a film of the
    product. The others wait in the order they asked.

The tests are in `tests/contract/film/`.
