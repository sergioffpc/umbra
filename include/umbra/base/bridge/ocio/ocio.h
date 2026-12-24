// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenColorIO, the library that umbra converts colors with. This
// file owns what a color space is, how linear values differ from encoded ones,
// the one color space that umbra computes in, and how a picture is fitted to a
// screen.
//
// What the bridge does. OpenColorIO knows many color spaces, and how to go from
// one to another. It reads them from a config, a file that names each space and
// describes it. The bridge:
// - loads the config of the process and checks it, once at startup;
// - converts colors from any space of the config into umbra's own, ACEScg;
// - converts finished pictures from ACEScg into the values that a screen takes;
// - returns what OpenColorIO throws as errors, and sends OpenColorIO's messages
//   to umbra's log, as the ocio component.
//
// The config is the one that the environment variable $OCIO names. Without
// $OCIO, it is OpenColorIO's built-in config for computer graphics (CG),
// ocio://cg-config-latest, the newest one that the OpenColorIO release ships.
// That config holds ACEScg, and the color spaces that scenes and textures are
// authored in.
//
// Color spaces. A color is stored as three numbers: how much red, how much
// green and how much blue. The numbers alone do not say which color it is. The
// red of one screen is purer than the red of another, so the same three numbers
// give two different colors. A color space says what the three numbers mean. It
// fixes three things:
// - Its primaries: exactly which red, which green and which blue the numbers
//   count. Each is given by its CIE 1931 chromaticity, two numbers x and y that
//   say which color it is, whatever its brightness (see
//   include/umbra/base/colorimetry/colorimetry.h).
// - Its white point: the chromaticity of (1, 1, 1), the color that equal
//   amounts of the three primaries make.
// - Its transfer function: how a stored number relates to an amount of light.
//
// The gamut of a color space is all the colors that its three primaries can
// mix.
//
// Linear and encoded values. In a linear space, a stored number is proportional
// to light: twice the number is twice the light. In an encoded space, the
// number has first gone through a curve. The reason is storage. Many image
// files keep each number in 8 bits, so it has only 256 steps from black to
// white. The eye tells two dark greys apart far better than two light ones. If
// each step were the same amount of light, the dark greys would show visible
// jumps. The curve gives the dark greys more of the steps. sRGB, the space of
// most images made for screens, is encoded:
//
//   stored in sRGB    0      0.25   0.5    0.75   1
//   light             0      0.05   0.21   0.52   1
//
// So a stored 0.5 is about a fifth of the light of 1, and not half of it.
//
// Why umbra computes with linear values. Light adds up. Two lamps that shine on
// one wall give it the sum of their light. A renderer adds and averages all the
// time: the light of several lamps, the samples of a pixel, the neighboring
// pixels of a texture. The result is right only when the numbers are
// proportional to light. For example, a pixel averages one black sample and one
// white one. It receives half the light of white, which is 0.5 in a linear
// space. An average of the sRGB values is 0.5 too, but a stored 0.5 stands for
// 0.21 of the light. That pixel is too dark. So umbra decodes every encoded
// value before any arithmetic touches it.
//
// Why umbra computes in one space. Numbers can be added only when they count
// the same thing. The purest red of sRGB, (1, 0, 0), is about (0.61, 0.07,
// 0.02) in ACEScg. The (1, 0, 0) of ACEScg is another red, far more saturated.
// Adding a triple of one space to a triple of the other gives a color that is
// right in neither. So umbra converts every color into one space as soon as it
// reads the color. That one space is the reference color space.
//
// ACEScg. umbra's reference color space is ACEScg
// (docs/adr/0007-spectral-rendering-from-acescg.md). It is linear. An ACEScg
// value in umbra is an amount of light, radiance (see
// include/umbra/render/frontend/delegate/light.h), or the share of the light
// that a surface reflects. ACEScg's gamut is much wider than sRGB's, and holds
// the colors that scenes are authored in. These are the chromaticities (x, y)
// of both:
//
//              ACEScg                sRGB
//   red        (0.713, 0.293)        (0.64, 0.33)
//   green      (0.165, 0.830)        (0.30, 0.60)
//   blue       (0.128, 0.044)        (0.15, 0.06)
//   white      (0.32168, 0.33767)    (0.3127, 0.3290)
//
// ACEScg's primaries are named AP1, and sRGB's Rec.709. ACEScg's white is close
// to a standard daylight named D60. sRGB's white is D65, a slightly bluer one.
//
// ACEScg is the color space of all render data, and of every texel, a pixel of
// a texture, once it is read. The render delegate converts a color into ACEScg
// as it reads the color from the stage. A texture keeps its file and the name
// of its color space, and its texels convert as they are read. A few images
// hold no color, though they are stored as one: directions, roughness, masks.
// Their space is called raw, and their numbers are never converted.
//
// How a color converts. OpenColorIO takes three steps from one space to
// another:
// 1. It decodes the three numbers, if the first space is encoded. They are then
//    proportional to light.
// 2. It computes the three new numbers. Each is a weighted sum of the three old
//    ones, so there are nine weights. They follow from the primaries and the
//    white of both spaces, and take in the chromatic adaptation below.
// 3. It encodes the result, if the second space is encoded. ACEScg is linear,
//    so a conversion into it has no such step.
//
// The config names each color space, and gives it aliases such as
// "lin_rec709_scene" or "srgb_texture". It says how to reach the config's own
// reference space from each. So the config leads from any space to any other.
//
// Chromatic adaptation. The two spaces may not have the same white. The white
// of sRGB, carried over to ACEScg exactly, is no longer (1, 1, 1), but a
// slightly bluish color. Yet whoever painted a wall white in sRGB meant white.
// And people do see it so: after a moment under a lamp, a person takes the
// color of the lamp's light for white. So the conversion shifts every color a
// little, by the amount that brings one white onto the other. This shift is the
// chromatic adaptation. With it, (1, 1, 1) in sRGB is (1, 1, 1) in ACEScg.
//
// Displays and views. A picture in ACEScg cannot go to a screen as it is, for
// three reasons:
// - A scene has light of any strength, such as the sun, and a screen has a
//   brightest light it can give.
// - A screen's gamut is narrower than ACEScg's.
// - A screen expects encoded values, in a curve of its own.
//
// A config names displays, which are kinds of screen, and gives each some
// views. A view is one way to fit the light of a scene to that display. It
// works in three steps:
// 1. It compresses the brightness with a curve, the tone scale. Dark and middle
//    tones stay apart. The brighter a tone is, the more it is squeezed, so that
//    none goes past the brightest light of the screen:
//
//   light on the screen
//     ▲ ╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌╌  brightest light of the screen
//     │           ▂▄▅▆▆▇▇▇▇▇▇
//     │     ▁▃▅▇█████████████
//     │  ▂▅██████████████████
//     └──────────────────────▶ light in the scene
//
// 2. It brings the colors that the screen cannot show into the screen's gamut.
// 3. It encodes the result as the screen expects.
//
// umbra's movies are made through such a view
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). See
// include/umbra/movie/encode.h for the display and the view they use. A display
// of OpenColorIO is not umbra's display, tev, which `--display` opens.
//
// Sources:
// - Academy of Motion Picture Arts and Sciences, "ACEScg – A Working Space for
//   CG Render and Compositing", S-2014-004, 2014; the AP1 primaries and the
//   ACES white point.
// - IEC, "Multimedia systems and equipment – Colour measurement and management
//   – Part 2-1: Default RGB colour space – sRGB", IEC 61966-2-1:1999; the sRGB
//   transfer function.
// - ITU-R, "Parameter values for the HDTV standards for production and
//   international programme exchange", Recommendation BT.709; the Rec.709
//   primaries.

#pragma once

#include <array>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::base::bridge::ocio {

// Initializes OpenColorIO for the process. It routes OpenColorIO's messages
// into umbra's log, at the ocio component's threshold. It loads and validates
// the config, and makes it current. It logs OpenColorIO's version and the
// config's name at debug level. Call it once at startup, after
// diagnostic::SetLogSink. Fails with kUnavailable when the config cannot be
// loaded or is invalid.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// The current config, in the form in which two processes compare it.
struct ConfigText {
  // Where the config was read from. It is $OCIO's value, or the built-in
  // config's URI when $OCIO is unset or empty.
  std::string source;
  // The config's text, as OpenColorIO writes it. The text is the same for
  // the same config, wherever its file lies.
  std::string text;
};

// The current config of the process, as ConfigText holds it. Fails with
// kUnavailable when OpenColorIO cannot load or write the config.
[[nodiscard]] std::expected<ConfigText, core::Error> CurrentConfig();

// The name, in the current config, of the color space that `name` names or
// aliases. In the built-in config, "srgb_texture" gives
// "sRGB Encoded Rec.709 (sRGB)". Fails with kNotFound when the config has no
// such color space. Fails with kUnavailable when OpenColorIO fails.
[[nodiscard]] std::expected<std::string, core::Error> ColorSpaceName(
    std::string_view name);

// Converts `rgb` in place into ACEScg, from the color space that
// `color_space` names or aliases. `rgb` holds RGB triples one after another.
// Thread-safe. Fails with kNotFound when the config has no such color space,
// or no ACEScg. Fails with kInvalidArgument when `rgb` is not whole triples,
// or when the config cannot convert one space into the other.
[[nodiscard]] std::expected<void, core::Error> ConvertToAcescg(
    std::string_view color_space, std::span<float> rgb);

// Converts `pixels`, ACEScg colors, in place into the values that a screen
// takes. The screen is the config's display named `display`, and the view named
// `view` fits the light to it (see the file's description). The display's own
// curve then encodes the result, such as PQ for "Rec.2100-PQ - Display"
// (include/umbra/base/bridge/ffmpeg/movie.h). Thread-safe. Empty `pixels` only
// check that the config has ACEScg, the display and the view. Fails with
// kNotFound when the config lacks one of them. The error names the display and
// the view. Fails with kInvalidArgument when the config cannot convert.
[[nodiscard]] std::expected<void, core::Error> ConvertToDisplay(
    std::string_view display, std::string_view view,
    std::span<std::array<float, 3>> pixels);

}  // namespace umbra::base::bridge::ocio

UMBRA_ASSUME_NONNULL_END
