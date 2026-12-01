# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Tests of forge.bench_scenes: the generated scenes are the same on every
run and every machine, and their cache key follows what they are made of.

Usage: python3 -m unittest forge.bench_scenes_test
"""

import hashlib
import io
import unittest

from forge import bench_scenes

# Parameters small enough to generate in milliseconds: the content's
# determinism does not depend on the sizes.
SMALL = {
    "cloud": {"triangles": 64, "seed": 1},
    "forest": {"instances": 16, "segments": 6, "seed": 1},
    "subdiv": {"rows": 2, "columns": 2, "rings": 6, "sides": 4},
    "animated": {"frames": 3, "spheres": 4, "grid": 4, "seed": 1},
    "cornell_box": {"size": 64},
}


def digest(name: str, params: dict) -> str:
    """Returns the SHA-256 of the scene's text."""
    text = io.StringIO()
    bench_scenes.write_usda(name, params, text)
    return hashlib.sha256(text.getvalue().encode()).hexdigest()


class WriteUsdaTest(unittest.TestCase):
    """The text of a generated scene."""

    def test_every_scene_has_small_parameters_here(self):
        self.assertEqual(set(SMALL), set(bench_scenes.SCENES))

    def test_is_the_same_on_every_run(self):
        for name, params in SMALL.items():
            with self.subTest(name):
                self.assertEqual(digest(name, params), digest(name, params))

    def test_changes_with_the_parameters(self):
        for name, params in SMALL.items():
            first = next(iter(params))
            other = {**params, first: params[first] + 1}
            with self.subTest(name):
                self.assertNotEqual(digest(name, params), digest(name, other))

    def test_is_a_usda_layer_with_render_settings(self):
        for name, params in SMALL.items():
            text = io.StringIO()
            bench_scenes.write_usda(name, params, text)
            with self.subTest(name):
                self.assertTrue(text.getvalue().startswith("#usda 1.0\n"))
                self.assertIn(
                    'renderSettingsPrimPath = "/Render/bench"', text.getvalue()
                )
                self.assertIn('def RenderSettings "open"', text.getvalue())

    def test_every_scene_has_denoise_settings_of_a_frame_each(self):
        for name, params in SMALL.items():
            text = io.StringIO()
            bench_scenes.write_usda(name, params, text)
            with self.subTest(name):
                self.assertIn('def RenderSettings "denoise"', text.getvalue())
                self.assertIn('"denoise.$F4.exr"', text.getvalue())
                for source in ("albedo", "normal", "denoised"):
                    self.assertIn(
                        f'uniform string sourceName = "{source}"',
                        text.getvalue(),
                    )

    def test_the_cornell_box_is_the_example_in_millimetres(self):
        text = io.StringIO()
        bench_scenes.write_usda("cornell_box", SMALL["cornell_box"], text)
        self.assertIn(
            "subLayers = [@../../../examples/cornell_box.usda@]",
            text.getvalue(),
        )
        self.assertIn("metersPerUnit = 0.001", text.getvalue())
        self.assertIn("int2 resolution = (64, 64)", text.getvalue())

    def test_names_the_cornell_box_relative_to_its_own_directory(self):
        # A scene written elsewhere than build/bench/scenes still finds it.
        directory = bench_scenes.CORNELL_BOX.parent / "a" / "b"
        text = io.StringIO()
        bench_scenes.write_usda(
            "cornell_box", SMALL["cornell_box"], text, directory
        )
        self.assertIn("subLayers = [@../../cornell_box.usda@]", text.getvalue())

    def test_the_animated_scene_spans_its_frames(self):
        text = io.StringIO()
        bench_scenes.write_usda("animated", SMALL["animated"], text)
        self.assertIn("startTimeCode = 1", text.getvalue())
        self.assertIn("endTimeCode = 3", text.getvalue())


class SceneKeyTest(unittest.TestCase):
    """The key a generated scene is cached by."""

    def test_is_the_same_for_the_same_parameters(self):
        self.assertEqual(
            bench_scenes.scene_key("cloud", SMALL["cloud"]),
            bench_scenes.scene_key("cloud", dict(SMALL["cloud"])),
        )

    def test_changes_with_the_parameters(self):
        self.assertNotEqual(
            bench_scenes.scene_key("cloud", SMALL["cloud"]),
            bench_scenes.scene_key("cloud", {"triangles": 65, "seed": 1}),
        )

    def test_changes_with_the_scene(self):
        self.assertNotEqual(
            bench_scenes.scene_key("cloud", SMALL["cloud"]),
            bench_scenes.scene_key("forest", SMALL["cloud"]),
        )


if __name__ == "__main__":
    unittest.main()
