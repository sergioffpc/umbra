# A camera is a thin lens, a lens prescription or a panoramic projection

This decision revises
docs/adr/0016-subdivision-surfaces-are-diced-in-the-sync.md on how a
length on screen is measured.

It is decided and not built. umbra's camera is a pinhole, an orthographic
camera or a thin lens. None of the six issues below is built.

umbra's camera is a thin lens. A thin lens is an ideal lens with an
aperture and a focus distance. Its rays start on a disc and focus on a
plane parallel to the film. Six issues widen it:

- #612 traces camera rays through a real lens system read from its
  prescription. Distortion, vignetting and the bokeh's shape then come from
  the glass.
- #597 reads what Hydra's camera already carries: lens distortion, a split
  diopter and an anamorphic aperture.
- #598 adds an iris of N blades, and a shutter that opens over a curve.
- #590 tilts the plane of focus.
- #589 exposes each row of the image at its own time, as a CMOS sensor's
  rolling shutter does.
- #575 maps directions to the image by a panoramic projection, which no
  lens forms. The projection is equirectangular (latlong), fisheye or
  spherical. It serves VR, domes and environment bakes.

A prescription produces physically what distortion, tilt and an anamorphic
aperture approximate by parameters. Applied together, they would distort
twice. Also, every one of them except the shutter curve breaks what ADR
0016 assumes of a camera. To measure a length on screen, ADR 0016 assumes a
pinhole, whose pixels per radian are the same over the image. A distorted,
tilted or real lens magnifies some regions more than others. There, a
surface diced for a pinhole shows facets. A panoramic projection is not a
pinhole at all.

The thin lens includes the orthographic projection Hydra already gives.
ADR 0016 measures that projection in pixels per meter.

## The decision

- **Three camera models.** A camera is one of:
  - a **thin lens**, which reads Hydra's lens attributes (#597), the tilt
    (#590) and the polygonal iris (#598);
  - a **lens prescription** (#612), whose elements give distortion, tilt
    and the shape of the aperture. Hydra's lens attributes are ignored for
    it, with a warning. The polygonal iris shapes its aperture stop;
  - a **panoramic projection** (#575), whose rays leave one point, the
    eye. Each ray goes in the direction the projection gives its point of
    the image. It has no lens. Hydra's lens attributes, the aperture, the
    tilt and the iris are ignored for it, with a warning.
- **Time is the camera's in all three.** The shutter curve (#598) and the
  rolling shutter (#589) say when a ray samples the scene, not how it
  crosses the lens. They apply to every model. With a rolling shutter, the
  scene's motion is sampled over the shutter plus the readout.
- **A camera gives the dicing its magnification**, in pixels per radian
  seen from its eye. ADR 0016 measures a length on screen with that value
  in place of the pinhole's.
  - A lens reports the largest it reaches anywhere on its image. For an
    undistorted thin lens, that is the pinhole's. For a distorted or
    tilted one, it is the largest over the image. For a prescription, it
    is measured from the center of its entrance pupil.
  - A panoramic projection reports its angular resolution. For an
    equirectangular image, that is its width over 2π. For a fisheye, it is
    its image radius over half its field of view.

## Consequences

- No surface shows facets under any camera. The dicing is as fine as the
  most magnified region of the image needs.
- A camera may magnify unevenly, such as a fisheye's center against its
  rim. The regions it magnifies less are then diced finer than they need.
  The instances of a mesh that look smaller are already diced finer in the
  same way.
- A mesh is refined again when the camera's lens or its magnification
  changes, as when its view does (ADR 0016).
- ADR 0016 dices for the instance that looks largest over the shutter. A
  rolling shutter samples motion over a longer interval. The instance is
  then the one that looks largest over the readout too.
- An equirectangular image stretches toward its poles. There, one radian
  of the scene spans more pixels across than at the horizon. The dicing
  follows the angular resolution and not that stretch. The extra pixels at
  the poles repeat what a viewer of the panorama sees compressed back.
- The issues settle the rest:
  - the `umbra:` attributes of the projection, the prescription, the iris,
    the tilt and the readout;
  - how a prescription's magnification is computed.

## Panoramic projections as written (#575)

- A camera's projection is one of five:
  - Hydra's perspective and orthographic, of the thin lens;
  - `latlong` (equirectangular);
  - `fisheyeEquidistant`, whose radius is proportional to the angle from
    the axis;
  - `fisheyeEquisolid`, whose radius is proportional to twice the sine of
    its half-angle.

  "Spherical" is another name of the latlong, and is not a sixth.
- A panoramic projection is the camera's `umbra:projection` attribute.
  UsdGeomCamera's `projection` allows only perspective and orthographic.
  Hydra hands it on as an enum of those two.
- umbra refuses a camera that authors both `projection` and
  `umbra:projection`. The refusal names the camera, and comes before the
  render begins. One stage says one projection, and neither silently wins.
  - What counts is that `projection` is authored, since it always has its
    fallback.
  - Hydra does not tell authored from fallback. So the check reads the
    stage, where umbra already reads the render settings.
  - umbra refuses an unknown value alike.
- `umbra:fieldOfView` is in degrees.
  - For a latlong, it is the horizontal angle, 360 when absent. The
    vertical angle follows from the image's aspect, so that every pixel
    spans the same angle both ways. A vertical angle above 180 is refused.
  - For a fisheye, it is the angle across the image circle, 180 when absent
    and at most 360. The circle is inscribed in the image's shorter side.
    Outside the circle there is no ray, a color of 0 and an alpha of 0.
- A latlong image follows OpenEXR's latitude-longitude convention, in
  camera space. A dome light's latlong texture uses the same convention.
  The image's header carries `envmap` latlong. Rendered from a camera posed
  as a dome light, the image lights the scene back unrotated.
- A fisheye looks down the camera's −Z, with +Y up.
- A panoramic camera has no plane of the film to measure along. So its
  clipping range is a distance along each ray from the eye, the same in
  every direction. Its `depth` var is that distance, mapped linearly from
  near at 0 to far at 1.

## Omni-directional stereo (#576)

- A perspective stereo pair is two cameras on the stage and two products.
  UsdRender already says it. The convergence is each camera's
  `horizontalApertureOffset`, an off-axis shift. umbra reads no stereo rig.
- A panoramic stereo pair cannot be two cameras. Each direction needs the
  eyes apart across that direction, so every ray leaves its own point.
  Omni-directional stereo does so:
  - a ray leaves a circle around the eye, whose radius is half the
    interocular distance;
  - its origin is the point of the circle across its horizontal direction;
  - the point is to the left or the right, as its eye says.

  It applies to every panoramic projection.
- The distance is the camera's `umbra:interocularDistance`, in scene
  units, 0.064 m when absent.
- The eye is the product's `umbra:stereoEye`, `left` or `right`, since one
  camera serves both eyes. A product without it renders the center. On a
  camera that is not panoramic, `umbra:stereoEye` is refused before the
  render begins.
- Toward the zenith and the nadir, a ray has no horizontal direction. The
  eyes would turn abruptly about it. So the distance is scaled by the
  cosine of the ray's elevation. This merges the eyes smoothly at the
  poles, with no parameter.
- The clipping range and the `depth` var measure from each ray's origin.
