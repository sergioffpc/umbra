# A camera is a thin lens or a lens prescription

This decision revises
docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md on how a
length on screen is measured.

umbra's camera is a thin lens: an ideal lens with an aperture and a focus
distance, whose rays start on a disc and focus on a plane parallel to the
film. Five issues widen it:

- #612 traces camera rays through a real lens system read from its
  prescription, so distortion, vignetting and the bokeh's shape come from
  the glass;
- #597 reads what Hydra's camera already carries: lens distortion, a
  split diopter and an anamorphic aperture;
- #598 adds an iris of N blades and a shutter that opens over a curve;
- #590 tilts the plane of focus;
- #589 exposes each row of the image at its own time, as a CMOS sensor's
  rolling shutter does.

A prescription produces physically what distortion, tilt and an anamorphic
aperture approximate by parameters: applied together, they would distort
twice. And every one of them except the shutter curve breaks what
ADR 0016 assumes of a camera to measure a length on screen: that it is a
pinhole, whose pixels per radian are the same over the image. A distorted,
tilted or real lens magnifies some regions more than others, where a
surface diced for a pinhole shows facets.

## The decision

- **Two lens models.** A camera is either:
  - a **thin lens**, which reads Hydra's lens attributes (#597), the tilt
    (#590) and the polygonal iris (#598); or
  - a **lens prescription** (#612), whose elements give distortion, tilt
    and the shape of the aperture. Hydra's lens attributes are ignored for
    it, with a warning, and the polygonal iris shapes its aperture stop.
- **Time is the camera's in both.** The shutter curve (#598) and the
  rolling shutter (#589) say when a ray samples the scene, not how it
  crosses the lens, and apply to both models. With a rolling shutter, the
  interval the scene's motion is sampled over is the shutter plus the
  readout.
- **A camera gives the dicing its magnification.** Every camera reports
  the largest pixels per radian it reaches anywhere on its image, seen from
  its eye: the pinhole's for an undistorted thin lens, the largest over the
  image for a distorted or tilted one, and for a prescription, measured
  from the center of its entrance pupil. ADR 0016 measures a length on
  screen with that value in place of the pinhole's.

## Consequences

- No surface shows facets under any camera: the dicing is as fine as the
  most magnified region of the image needs.
- Where a camera magnifies unevenly, such as a fisheye's center against its
  rim, the regions it magnifies less are diced finer than they need, as the
  farther instances of a mesh already are.
- A mesh is refined again when the camera's lens or its magnification
  changes, as when its view does (ADR 0016).
- Motion sampled over a longer interval with a rolling shutter makes the
  instance closest to the camera over the shutter, which ADR 0016 dices
  for, the closest over the readout too.
- The `umbra:` attributes of the prescription, the iris, the tilt and the
  readout, and how a prescription's magnification is computed, are the
  issues' to settle.
