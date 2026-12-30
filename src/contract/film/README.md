# film

The `film` module holds the film: the memory in which umbra gathers an image
while it renders. For each pixel, a film holds the mean of the samples taken so
far, and how many they are. Several devices and several machines render samples
of one image, so their films have to be joined. The module says how a film is
laid out, which sample passes it holds, and how two films become one.

There are three films, and they share one layout:

- the device film, which a device renders into;
- the partial film, which a render node makes from the films of its devices;
- the product film, which the coordinator node makes from the partial films.

So the devices, a render node and the coordinator node agree on where every
number is (`docs/adr/0094-a-product-is-rendered-in-zones-of-image-tiles.md`,
`docs/adr/0058-films-count-samples-per-pixel-and-fold-by-kind.md`).

The module depends on `core`, `quantity`, `identity`, `math` and `product`. The
devices and the render backend render into its layout. A render node sends its
partial films through `protocol`. `run` folds them into the product films, and
`checkpoint` keeps them.

Public headers (`include/umbra/contract/film/`), each of which explains its
concepts in full:

- `film_layout.h`: what a film is. It is single-source.
  - `PlanFilm` plans a `FilmLayout`, plain data that a GPU reads as the host
    writes it. The count plane comes first: each pixel's number of samples. One
    plane of float32 means per render var follows, at most `kMaxFilmPlanes`.
  - `HasPlaneOf` says whether a layout holds a plane of a source, which a
    device asks once per product.
  - `PixelIndexOf` finds a pixel in a plane, and in a render buffer.
  - `UpdateMean` moves a mean toward the mean of a new batch, by the batch's
    share of the samples. `PassBatch` is a batch of passes, and `PassCounts`
    are the two counts that the update weighs.

  How a device takes its samples into the film is in
  `include/umbra/render/backend/pixel/accumulation.h`.
- `zone_passes.h`: `ZonePasses`, how many passes a film holds in each zone of
  its image. Passes of a part of a zone split it. `In` gives the fewest passes
  that an image tile of a zone holds, `Sum` adds two sets and gives none when
  an image tile's passes are more than their count holds, `Without` and
  `OutsideOf` take passes or zones out, and `ImageTilePasses` adds up the
  passes of every image tile. A
  partial film, a loss, the product film and a checkpoint carry them.
- `zone_pixels.h`: the film of zones, which holds the pixels of the image
  tiles of its zones and no other. A partial film crosses the network as one.
  - `PixelsIn` counts the pixels of a window.
  - `FilmImageTiles` holds the image tiles of a product's data window. It counts
    the pixels of a film of zones (`PixelsOf`), and gives them run by run, in
    the film's order (`Take`). A run is a row of an image tile. A `ZoneWalk`
    says how far a reader has come.
  - `LayoutOver`, of `film_layout.h`, lays the planes of a film out over the
    pixels of its zones.
- `host_film.h`: the copy of a device film in host memory, and the merge.
  - `HostFilm` is the copy. A lock guards it, and its count of passes is read
    without the lock.
  - `FilmHandOff` decides when a device gives its film to its `HostFilm`: after
    a step, when a `CopyRequest` asks
    (`include/umbra/contract/product/film_schedule.h`), before it waits for a
    zone, and after its last step. It knows how many passes the film holds in
    each image tile, which a CPU device's threads render apart, and how many a
    failed device loses.
  - On a render node, the device then starts again from zero passes, which is
    called swap and zero. `HostFilm::Add` adds each film to what the host
    holds. So each pass goes into one partial film only.
  - `TakeFilms` merges the host films into render buffers and a count plane,
    and empties them. Each pixel is the mean of the films' means, weighted by
    their counts. `MergeFilm` merges one film, and `FoldPixels` folds one plane
    as its fold kind says.
  - `Release` and `Reuse` pass the memory of a film to a film of the next frame.
- `film_carry.h`: `FilmCarry`, which passes the memory of a finished frame's
  host films to the next frame of the same product. The next frame usually
  begins while the frame before still renders, so its films wait for the memory.
- `product_film.h`: `ProductFilm`, the film of the whole image.
  - It has two buffers, reserved as the run starts. Each chunk of a partial film
    is folded with the current buffer into the second one, in the image tiles
    of the film's zones. After the last chunk, those image tiles are copied
    into the current buffer. So a film costs what its zones hold, whatever the
    size of the image.
  - If a partial film is cut short, the current buffer is untouched, and the
    passes of that film are rendered again.
  - One render node at a time may send a film of the product. The others wait in
    the order in which they asked.
  - A resumed render starts from the film of its checkpoint.

The tests are in `tests/contract/film/`.
