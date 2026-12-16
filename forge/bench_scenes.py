# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Generates the scenes that the macro benchmarks render.

Each scene stands for one kind of production load, at a size that makes
its phase measurable, and is the same on every run and every machine: the
generator draws from Python's seeded Mersenne Twister and writes every
number with six significant digits.

- ``cloud``: a million triangles of a soup, each its own random plane in a
  cube, as the cloud of benchmarks/fixtures/scenes.h: one large mesh, whose
  sync copies it and whose commit builds one large structure.
- ``forest``: a PointInstancer of ten thousand trees, three prototypes of a
  trunk and a crown, on a ground plane: few triangles held, many instances,
  as a set dressed with props.
- ``subdiv``: a grid of Catmull-Clark tori, a quad cage each, which the sync
  dices to the pixels the camera sees them at (ADR 0016).
- ``animated``: spheres orbiting over a rippling grid, frame 1 to 8: each
  later frame syncs and commits only the transforms and points that
  changed, as a shot renders.
- ``cornell_box``: the Cornell box of examples/, a handful of quads under
  an area light: a scene whose frame is little but its pixels, so that a
  denoise of it costs what any image of its size costs.

Every scene has three RenderSettings: ``/Render/bench``, which the macro
benchmarks render (640 x 360, 16 samples per pixel, the color only);
``/Render/open``, the same with 1 sample per pixel, for a benchmark that
times the load and the sync and wants the rest of the frame short; and
``/Render/denoise``, three times as wide and as high (1920 x 1080), at 1
sample per pixel, whose product holds the color, the albedo and the normal
it denoises from, and the denoised color.

A scene is written as ``.usda`` and converted by OpenUSD's ``usdcat`` into
``.usdc``, the binary format production scenes come in, under
build/bench/scenes/. The ``.usdc`` is kept with the key it was made from,
the hash of this file and the scene's parameters, and made again only when
the key changes.
"""

from collections.abc import Callable, Iterable, Mapping
import hashlib
import json
import math
import os
import pathlib
import random
import shutil
import subprocess
import sys
from typing import Any, TextIO

from checks import git

SCENES_DIR = git.REPO_ROOT / "build" / "bench" / "scenes"
# The settings the macro benchmarks render, and those of a session opened
# only to time its load and sync.
BENCH_SETTINGS = "/Render/bench"
OPEN_SETTINGS = "/Render/open"
# The settings of the denoise's benchmarks, and how many times the bench
# settings' width and height their image is: 1920 x 1080 for a 16:9 scene,
# a frame of the size a shot denoises.
DENOISE_SETTINGS = "/Render/denoise"
DENOISE_SCALE = 3
# The Cornell box of the examples, which the cornell_box scene renders.
CORNELL_BOX = git.REPO_ROOT / "examples" / "cornell_box.usda"

Vector = tuple[float, float, float]


class SceneError(Exception):
    """A scene cannot be generated: usdcat is missing or fails."""


def number(value: float) -> str:
    """Returns `value` as the scene writes every number: six significant
    digits, and no negative zero."""
    text = f"{value:.6g}"
    return "0" if text == "-0" else text


def vector(value: Iterable[float]) -> str:
    """Returns a tuple of numbers in USD's syntax: "(x, y, z)"."""
    return "(" + ", ".join(number(part) for part in value) + ")"


def vectors(values: Iterable[Iterable[float]]) -> str:
    """Returns an array of tuples in USD's syntax."""
    return "[" + ", ".join(vector(value) for value in values) + "]"


def integers(values: Iterable[int]) -> str:
    """Returns an array of integers in USD's syntax."""
    return "[" + ", ".join(str(value) for value in values) + "]"


def normalize(value: Vector) -> Vector:
    """Returns `value` scaled to unit length."""
    length = math.sqrt(sum(part * part for part in value))
    return (value[0] / length, value[1] / length, value[2] / length)


def cross(a: Vector, b: Vector) -> Vector:
    """Returns the cross product a x b."""
    return (
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    )


def gaussian_vector(rng: random.Random) -> Vector:
    """Returns a vector of normal deviates, whose direction is uniform on
    the sphere."""
    return (rng.gauss(0, 1), rng.gauss(0, 1), rng.gauss(0, 1))


def write_header(
    out: TextIO,
    doc: str,
    frames: int = 1,
    meters_per_unit: float = 1,
    sublayers: Iterable[str] = (),
) -> None:
    """Writes the layer's metadata: Y up, frames 1 to `frames`, in units of
    `meters_per_unit`, over `sublayers`, the paths of the layers below it."""
    out.write("#usda 1.0\n(\n")
    out.write(f'    doc = "{doc}"\n')
    out.write('    defaultPrim = "World"\n')
    out.write(f"    metersPerUnit = {number(meters_per_unit)}\n")
    out.write('    upAxis = "Y"\n')
    out.write(f'    renderSettingsPrimPath = "{BENCH_SETTINGS}"\n')
    out.write("    startTimeCode = 1\n")
    out.write(f"    endTimeCode = {frames}\n")
    paths = ", ".join(f"@{path}@" for path in sublayers)
    if paths:
        out.write(f"    subLayers = [{paths}]\n")
    out.write(")\n\n")


def write_camera(out: TextIO, position: Vector, tilt: float) -> None:
    """Writes /World/camera at `position`, looking down -Z, pitched by
    `tilt` degrees: a 35 mm lens on a 16:9 gate of 36 mm. Writes the light of
    the scene beside it."""
    out.write('    def Camera "camera"\n    {\n')
    out.write("        float focalLength = 35\n")
    out.write("        float horizontalAperture = 36\n")
    out.write("        float verticalAperture = 20.25\n")
    out.write("        float2 clippingRange = (0.01, 1000)\n")
    out.write(f"        double3 xformOp:translate = {vector(position)}\n")
    out.write(f"        float xformOp:rotateX = {number(tilt)}\n")
    out.write(
        '        uniform token[] xformOpOrder = ["xformOp:translate",'
        ' "xformOp:rotateX"]\n'
    )
    out.write("    }\n\n")
    # A distant light would light nothing: CPU devices sample only the lights
    # that have an area. This sphere, 100 m away, stands for the sun.
    out.write('    def SphereLight "sun"\n    {\n')
    out.write("        float inputs:radius = 10\n")
    out.write("        float inputs:intensity = 100\n")
    out.write("        double3 xformOp:translate = (0, 77, 64)\n")
    out.write('        uniform token[] xformOpOrder = ["xformOp:translate"]\n')
    out.write("    }\n\n")


def write_mesh(
    out: TextIO,
    name: str,
    points: list[Vector],
    counts: list[int],
    indices: list[int],
    indent: str = "    ",
    scheme: str = "none",
    extra: Iterable[str] = (),
) -> None:
    """Writes a Mesh prim of `points` and its faces, `counts` vertices each.

    Args:
        scheme: Its subdivisionScheme: "none" for a polygon mesh, whose
            faces are rendered as they are; USD's fallback is catmullClark.
        extra: More lines of the prim, such as its transform.
    """
    inner = indent + "    "
    out.write(f'{indent}def Mesh "{name}"\n{indent}{{\n')
    out.write(f"{inner}uniform bool doubleSided = 1\n")
    out.write(f'{inner}uniform token subdivisionScheme = "{scheme}"\n')
    out.write(f"{inner}int[] faceVertexCounts = {integers(counts)}\n")
    out.write(f"{inner}int[] faceVertexIndices = {integers(indices)}\n")
    out.write(f"{inner}point3f[] points = {vectors(points)}\n")
    for line in extra:
        out.write(f"{inner}{line}\n")
    out.write(f"{indent}}}\n")


def write_render(out: TextIO, resolution: tuple[int, int] = (640, 360)) -> None:
    """Writes /Render: the bench and open settings at `resolution`, one
    product each with the color var, and the denoise settings at
    DENOISE_SCALE times it, whose product denoises its color."""
    width, height = resolution
    color = ["color"]
    denoised = ["color", "albedo", "normal", "denoised"]
    out.write('def Scope "Render"\n{\n')
    for settings, scale, samples, product_vars in (
        ("bench", 1, 16, color),
        ("open", 1, 1, color),
        ("denoise", DENOISE_SCALE, 1, denoised),
    ):
        out.write(f'    def RenderSettings "{settings}"\n    {{\n')
        out.write("        rel camera = </World/camera>\n")
        out.write(
            f"        int2 resolution = ({width * scale}, {height * scale})\n"
        )
        out.write(f"        int umbra:samplesPerPixel = {samples}\n")
        out.write(f"        rel products = </Render/{settings}_product>\n")
        out.write("    }\n\n")
        out.write(f'    def RenderProduct "{settings}_product"\n    {{\n')
        out.write(f'        token productName = "{settings}.$F4.exr"\n')
        targets = ", ".join(f"</Render/vars/{var}>" for var in product_vars)
        out.write(f"        rel orderedVars = [{targets}]\n")
        out.write("    }\n\n")
    out.write('    def Scope "vars"\n    {\n')
    for var in denoised:
        out.write(f'        def RenderVar "{var}"\n        {{\n')
        out.write(f'            uniform string sourceName = "{var}"\n')
        out.write("        }\n")
    out.write("    }\n}\n")


def uv_sphere(
    centre: Vector, radius: float, sides: int, rings: int
) -> tuple[list[Vector], list[int], list[int]]:
    """Returns a sphere of `sides` x `rings` faces: quads, and triangles
    at the poles."""
    points: list[Vector] = [(centre[0], centre[1] + radius, centre[2])]
    for ring in range(1, rings):
        polar = math.pi * ring / rings
        for side in range(sides):
            azimuth = 2 * math.pi * side / sides
            points.append(
                (
                    centre[0] + radius * math.sin(polar) * math.cos(azimuth),
                    centre[1] + radius * math.cos(polar),
                    centre[2] + radius * math.sin(polar) * math.sin(azimuth),
                )
            )
    points.append((centre[0], centre[1] - radius, centre[2]))
    bottom = len(points) - 1
    counts: list[int] = []
    indices: list[int] = []
    for side in range(sides):
        nxt = (side + 1) % sides
        counts.append(3)
        indices += [0, 1 + nxt, 1 + side]
    for ring in range(rings - 2):
        row = 1 + ring * sides
        for side in range(sides):
            nxt = (side + 1) % sides
            counts.append(4)
            indices += [
                row + side,
                row + nxt,
                row + sides + nxt,
                row + sides + side,
            ]
    last = 1 + (rings - 2) * sides
    for side in range(sides):
        nxt = (side + 1) % sides
        counts.append(3)
        indices += [bottom, last + side, last + nxt]
    return points, counts, indices


def cloud(
    params: Mapping[str, Any], out: TextIO, directory: pathlib.Path
) -> None:
    """Writes the cloud: `triangles` equilateral triangles, centres uniform
    in [-1, 1]^3, each in a random plane at a random angle, of edge
    2 / cbrt(triangles), so that the cloud's opacity does not depend on
    its size."""
    del directory  # Unused: the scene names no other file.
    count = params["triangles"]
    rng = random.Random(params["seed"])
    radius = 2 / math.cbrt(count) / math.sqrt(3)
    points: list[Vector] = []
    for _ in range(count):
        centre = (rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1))
        u = normalize(gaussian_vector(rng))
        v = normalize(cross(u, gaussian_vector(rng)))
        angle = rng.uniform(0, 2 * math.pi)
        for corner in range(3):
            theta = angle + 2 * math.pi * corner / 3
            c, s = radius * math.cos(theta), radius * math.sin(theta)
            points.append(
                (
                    centre[0] + c * u[0] + s * v[0],
                    centre[1] + c * u[1] + s * v[1],
                    centre[2] + c * u[2] + s * v[2],
                )
            )
    write_header(out, f"A cloud of {count} triangles, for umbra's benchmarks.")
    out.write('def Xform "World"\n{\n')
    write_camera(out, (0, 0, 3), 0)
    write_mesh(out, "cloud", points, [3] * count, list(range(3 * count)))
    out.write("}\n\n")
    write_render(out)


def forest(
    params: Mapping[str, Any], out: TextIO, directory: pathlib.Path
) -> None:
    """Writes the forest: `instances` trees of three prototypes, a trunk
    and a crown of `segments` sides each, placed, turned and scaled at
    random over a 100 m square."""
    del directory  # Unused: the scene names no other file.
    count = params["instances"]
    segments = params["segments"]
    rng = random.Random(params["seed"])
    write_header(
        out, f"A forest of {count} instanced trees, for umbra's benchmarks."
    )
    out.write('def Xform "World"\n{\n')
    write_camera(out, (0, 6, 60), -5)
    ground = [(-60, 0, -60), (60, 0, -60), (60, 0, 60), (-60, 0, 60)]
    write_mesh(out, "ground", ground, [4], [0, 3, 2, 1])
    out.write('\n    def PointInstancer "trees"\n    {\n')
    prototypes = ", ".join(
        f"</World/trees/prototypes/tree{k}>" for k in range(3)
    )
    out.write(f"        rel prototypes = [{prototypes}]\n")
    indices = [rng.randrange(3) for _ in range(count)]
    positions = [
        (rng.uniform(-50, 50), 0, rng.uniform(-50, 50)) for _ in range(count)
    ]
    orientations = []
    for _ in range(count):
        half = rng.uniform(0, math.pi)
        orientations.append((math.cos(half), 0, math.sin(half), 0))
    scales = []
    for _ in range(count):
        scale = rng.uniform(0.7, 1.3)
        scales.append((scale, scale, scale))
    out.write(f"        int[] protoIndices = {integers(indices)}\n")
    out.write(f"        point3f[] positions = {vectors(positions)}\n")
    out.write(f"        quath[] orientations = {vectors(orientations)}\n")
    out.write(f"        float3[] scales = {vectors(scales)}\n\n")
    out.write('        def Scope "prototypes"\n        {\n')
    for k in range(3):
        height = 4 + k
        out.write(f'            def Xform "tree{k}"\n            {{\n')
        trunk, trunk_counts, trunk_indices = cylinder(0.25, height, segments)
        write_mesh(out, "trunk", trunk, trunk_counts, trunk_indices, " " * 16)
        crown, crown_counts, crown_indices = uv_sphere(
            (0, height, 0), 1.5 + 0.5 * k, 2 * segments, segments
        )
        write_mesh(out, "crown", crown, crown_counts, crown_indices, " " * 16)
        out.write("            }\n")
    out.write("        }\n    }\n}\n\n")
    write_render(out)


def cylinder(
    radius: float, height: float, sides: int
) -> tuple[list[Vector], list[int], list[int]]:
    """Returns an open cylinder on the ground, along +Y: `sides` quads."""
    points: list[Vector] = []
    for y in (0, height):
        for side in range(sides):
            azimuth = 2 * math.pi * side / sides
            points.append(
                (radius * math.cos(azimuth), y, radius * math.sin(azimuth))
            )
    indices: list[int] = []
    for side in range(sides):
        nxt = (side + 1) % sides
        indices += [side, sides + side, sides + nxt, nxt]
    return points, [4] * sides, indices


def torus(
    centre: Vector, rings: int, sides: int
) -> tuple[list[Vector], list[int], list[int]]:
    """Returns a torus in the XY plane, facing +Z: radii 1 and 0.35, a cage
    of `rings` x `sides` quads."""
    points: list[Vector] = []
    for ring in range(rings):
        major = 2 * math.pi * ring / rings
        for side in range(sides):
            minor = 2 * math.pi * side / sides
            distance = 1 + 0.35 * math.cos(minor)
            points.append(
                (
                    centre[0] + distance * math.cos(major),
                    centre[1] + distance * math.sin(major),
                    centre[2] + 0.35 * math.sin(minor),
                )
            )
    indices: list[int] = []
    for ring in range(rings):
        nring = (ring + 1) % rings
        for side in range(sides):
            nside = (side + 1) % sides
            indices += [
                ring * sides + side,
                nring * sides + side,
                nring * sides + nside,
                ring * sides + nside,
            ]
    return points, [4] * (rings * sides), indices


def subdiv(
    params: Mapping[str, Any], out: TextIO, directory: pathlib.Path
) -> None:
    """Writes the subdivision scene: `rows` x `columns` Catmull-Clark tori,
    a cage of `rings` x `sides` quads each, 3 m apart, facing the camera."""
    del directory  # Unused: the scene names no other file.
    rows, columns = params["rows"], params["columns"]
    write_header(
        out,
        f"{rows * columns} Catmull-Clark tori, for umbra's benchmarks.",
    )
    out.write('def Xform "World"\n{\n')
    distance = 3 * max(rows, columns) * 1.1
    write_camera(out, (0, 0, distance), 0)
    for row in range(rows):
        for column in range(columns):
            centre = (
                3 * (column - (columns - 1) / 2),
                3 * (row - (rows - 1) / 2),
                0,
            )
            points, counts, indices = torus(
                centre, params["rings"], params["sides"]
            )
            write_mesh(
                out,
                f"torus_{row}_{column}",
                points,
                counts,
                indices,
                scheme="catmullClark",
            )
    out.write("}\n\n")
    write_render(out)


def animated(
    params: Mapping[str, Any], out: TextIO, directory: pathlib.Path
) -> None:
    """Writes the animated scene: frames 1 to `frames` of `spheres` spheres
    orbiting at random speeds over a `grid` x `grid` quad grid whose points
    ripple, a time sample per frame each."""
    del directory  # Unused: the scene names no other file.
    frames = params["frames"]
    rng = random.Random(params["seed"])
    write_header(
        out,
        f"Spheres orbiting over a rippling grid, {frames} frames, for umbra's"
        " benchmarks.",
        frames,
    )
    out.write('def Xform "World"\n{\n')
    write_camera(out, (0, 3, 14), -12)
    sphere, sphere_counts, sphere_indices = uv_sphere((0, 0, 0), 0.4, 32, 16)
    for index in range(params["spheres"]):
        orbit = rng.uniform(2, 5)
        start = rng.uniform(0, 2 * math.pi)
        speed = rng.uniform(0.05, 0.2)
        height = rng.uniform(0.5, 2.5)
        samples = ",\n".join(
            f"            {frame}: "
            + vector(
                (
                    orbit * math.cos(start + speed * frame),
                    height,
                    orbit * math.sin(start + speed * frame),
                )
            )
            for frame in range(1, frames + 1)
        )
        write_mesh(
            out,
            f"sphere{index}",
            sphere,
            sphere_counts,
            sphere_indices,
            extra=(
                "double3 xformOp:translate.timeSamples = {\n"
                + samples
                + "\n        }",
                'uniform token[] xformOpOrder = ["xformOp:translate"]',
            ),
        )
    size = params["grid"]
    counts = [4] * (size * size)
    indices: list[int] = []
    for row in range(size):
        for column in range(size):
            corner = row * (size + 1) + column
            indices += [
                corner,
                corner + size + 1,
                corner + size + 2,
                corner + 1,
            ]
    samples = []
    for frame in range(1, frames + 1):
        points = []
        for row in range(size + 1):
            for column in range(size + 1):
                x = 12 * column / size - 6
                z = 12 * row / size - 6
                y = 0.3 * math.sin(1.5 * x + 0.5 * frame) * math.cos(z)
                points.append((x, y, z))
        samples.append(f"            {frame}: {vectors(points)}")
    out.write('    def Mesh "grid"\n    {\n')
    out.write("        uniform bool doubleSided = 1\n")
    out.write('        uniform token subdivisionScheme = "none"\n')
    out.write(f"        int[] faceVertexCounts = {integers(counts)}\n")
    out.write(f"        int[] faceVertexIndices = {integers(indices)}\n")
    out.write(
        "        point3f[] points.timeSamples = {\n"
        + ",\n".join(samples)
        + "\n        }\n"
    )
    out.write("    }\n}\n\n")
    write_render(out)


def cornell_box(
    params: Mapping[str, Any], out: TextIO, directory: pathlib.Path
) -> None:
    """Writes the Cornell box: the example's layer, in millimetres, under
    the benchmarks' settings, its bench images `size` pixels square.

    The example is a sublayer, named relative to `directory`, where the
    scene is written, so the scene renders the example as it is now and its
    key does not depend on it."""
    size = params["size"]
    write_header(
        out,
        "The Cornell box of the examples, for umbra's benchmarks.",
        meters_per_unit=0.001,
        sublayers=[os.path.relpath(CORNELL_BOX, directory)],
    )
    write_render(out, (size, size))


# Each scene's generator and the parameters the benchmarks render it with.
SCENES: dict[
    str,
    tuple[
        Callable[[Mapping[str, Any], TextIO, pathlib.Path], None],
        dict[str, int],
    ],
] = {
    "cloud": (cloud, {"triangles": 1_000_000, "seed": 1}),
    "forest": (forest, {"instances": 10_000, "segments": 24, "seed": 1}),
    "subdiv": (subdiv, {"rows": 8, "columns": 8, "rings": 24, "sides": 12}),
    "animated": (
        animated,
        {"frames": 8, "spheres": 64, "grid": 128, "seed": 1},
    ),
    "cornell_box": (cornell_box, {"size": 512}),
}


def write_usda(
    name: str,
    params: Mapping[str, Any],
    out: TextIO,
    directory: pathlib.Path = SCENES_DIR,
) -> None:
    """Writes scene `name`, made with `params`, to `out` as usda text, for
    a file in `directory`, which the paths of the files it names are
    relative to."""
    SCENES[name][0](params, out, directory)


def scene_key(name: str, params: Mapping[str, Any]) -> str:
    """Returns the key a generated scene is cached by: the SHA-256 of this
    generator's source, the scene's name and its parameters."""
    digest = hashlib.sha256(pathlib.Path(__file__).read_bytes())
    digest.update(json.dumps([name, params], sort_keys=True).encode())
    return digest.hexdigest()


def find_usdcat() -> str:
    """Returns OpenUSD's usdcat: on PATH, or in bin/ of a prefix of
    CMAKE_PREFIX_PATH, where the dependency image installs OpenUSD.

    Raises:
        SceneError: There is none.
    """
    found = shutil.which("usdcat")
    if found:
        return found
    for prefix in os.environ.get("CMAKE_PREFIX_PATH", "").split(os.pathsep):
        candidate = pathlib.Path(prefix) / "bin" / "usdcat"
        if prefix and os.access(candidate, os.X_OK):
            return str(candidate)
    raise SceneError(
        "usdcat was not found on PATH or in bin/ of CMAKE_PREFIX_PATH:"
        " the scenes cannot be converted to .usdc"
    )


def generate(name: str, directory: pathlib.Path = SCENES_DIR) -> pathlib.Path:
    """Returns scene `name` as .usdc in `directory`, generated and
    converted unless the one there was made with the same key.

    Raises:
        SceneError: usdcat is missing or fails.
    """
    params = SCENES[name][1]
    key = scene_key(name, params)
    usdc = directory / f"{name}.usdc"
    key_file = directory / f"{name}.key"
    if usdc.is_file() and key_file.is_file():
        if key_file.read_text(encoding="utf-8").strip() == key:
            return usdc
    directory.mkdir(parents=True, exist_ok=True)
    usda = directory / f"{name}.usda"
    print(f"Generating {usdc.relative_to(git.REPO_ROOT)}", file=sys.stderr)
    with usda.open("w", encoding="utf-8") as out:
        write_usda(name, params, out, directory)
    key_file.unlink(missing_ok=True)
    status = subprocess.run(
        [find_usdcat(), str(usda), "-o", str(usdc)], check=False
    ).returncode
    usda.unlink()
    if status:
        raise SceneError(f"usdcat failed on {name}.usda with status {status}")
    key_file.write_text(key + "\n", encoding="utf-8")
    return usdc
