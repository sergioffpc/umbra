// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenColorIO, umbra's color management. OpenColorIO's
// diagnostics go to umbra's log as the ocio component. The process's current
// config is the one $OCIO names. Without $OCIO, it is OpenColorIO's built-in
// ACES computer-graphics (CG) config, ocio://cg-config-latest. That config is
// the newest one the OpenColorIO release ships. It holds ACEScg, and the
// scene-linear and texture color spaces that scenes are authored in. ACEScg
// is the reference color space
// (docs/adr/0007-spectral-rendering-from-acescg.md). This file owns color
// spaces, the reference color space and the transforms between them.
//
// Color spaces. An RGB triple means a color only within a color space. The
// color space fixes three things:
// - Its primaries: the colors of pure red, green and blue. Each is given by
//   its CIE 1931 chromaticity (x, y). A chromaticity is the coordinates of a
//   color's hue and saturation, without its brightness.
// - Its white point: the chromaticity of (1, 1, 1).
// - Its transfer function: how the stored values relate to light.
//
// A scene-linear space stores values proportional to the light. Such values
// are radiance or reflectance. Radiance is the flux a ray carries per unit
// projected area and solid angle, in W/(m²·sr) (see
// include/umbra/render/frontend/delegate/light.h). In a linear space, adding
// light adds values. An encoded space, such as sRGB, stores values through a
// curve instead. The curve spends its precision where the eye is most
// sensitive. sRGB decodes a value V ∈ [0, 1] into a linear L:
//
//   L = V / 12.92                   for V ≤ 0.04045
//   L = ((V + 0.055) / 1.055)²·⁴    above
//
// The primaries of sRGB are Rec.709's: red (0.64, 0.33), green (0.30, 0.60)
// and blue (0.15, 0.06). Its white point is D65, (0.3127, 0.3290). A raw
// space holds no color at all, such as normals, roughness or masks. Its
// values are not converted.
//
// Linear. A renderer computes in a linear space because light is linear. The
// radiance reaching a point is the sum of what each light and each surface
// sends it. A surface reflects the radiance it receives, scaled by its
// reflectance. A pixel is the mean of its samples. Sums, products and means
// give the right light only on values proportional to it. On encoded values
// they do not. The sRGB value 0.5 decodes to 0.214, about a fifth of the
// light of 1.0, not half. A mean of encoded samples would thus come out too
// dark or too bright. So would a filtered texture, or a light added to an
// encoded color. The renderer therefore decodes every encoded value before
// any arithmetic touches it.
//
// One space. A renderer also computes in one space. The same triple names
// different colors in spaces of different primaries. The pure red of sRGB,
// (1, 0, 0), is about (0.61, 0.07, 0.02) in ACEScg. The (1, 0, 0) of ACEScg
// is a far more saturated red. Adding a triple of one space to a triple of
// another mixes two meanings of red, green and blue. The result is a color
// that neither space would give. The renderer therefore converts every color
// into the one space it computes in, as soon as it reads the color.
//
// Conversion. Between two linear spaces, a color converts by a 3 × 3 matrix.
// Each space has a matrix M that takes its RGB to CIE XYZ, built from its
// primaries and white point. Then
//
//   RGB_dst = M_dst⁻¹ · A · M_src · RGB_src
//
// with A a chromatic adaptation. A maps one white point onto the other, as
// the eye adapts to the white of the light. An encoded space is first decoded
// by its transfer function. OpenColorIO builds these transforms from its
// config. The config names each color space, with aliases such as
// "lin_rec709_scene" or "srgb_texture". It also says how each space reaches
// the config's own reference.
//
// ACEScg. umbra computes every color in ACEScg. It is the color space of all
// render data, and of every texel once read. ACEScg is linear. Its primaries
// are the AP1 of ACES: red (0.713, 0.293), green (0.165, 0.830) and blue
// (0.128, 0.044). That gamut is much wider than Rec.709's, and holds the
// colors that scenes are authored in. Its white point is the ACES white
// point, (0.32168, 0.33767), near D60. The render delegate converts a color
// value into ACEScg as it syncs the value. A texture keeps its file and the
// name of its color space. Its texels convert as they are read.
// docs/adr/0007-spectral-rendering-from-acescg.md decides how a color becomes
// a spectrum.
//
// Displays and views. A physical display shows none of this as it is. Its
// light is limited, and its gamut is narrower than ACEScg's. Its signal is
// encoded by a transfer function of its own. A scene's light spans many more
// stops than any display. The config of OpenColorIO names displays, each with
// views. A view maps scene-linear light onto a display. It compresses the
// range by a tone scale, and the gamut into the display's. An image then
// looks on that display as the scene would to an eye adapted to it. umbra's
// movies are made through such a view
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md). An
// OpenColorIO display is not umbra's display, tev, which `--display` opens.
//
// Sources:
// - Academy of Motion Picture Arts and Sciences, "ACEScg – A Working Space
//   for CG Render and Compositing", S-2014-004, 2014; the AP1 primaries and
//   the ACES white point.
// - IEC, "Multimedia systems and equipment – Colour measurement and
//   management – Part 2-1: Default RGB colour space – sRGB",
//   IEC 61966-2-1:1999; the sRGB transfer function.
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

// Converts `pixels`, ACEScg colors, in place into the signal of an
// OpenColorIO display of the current config. The display is named `display`,
// and the conversion goes through its view named `view`. The view's look and
// tone scale map the scene's light to the display's. The display then
// encodes the light as it expects, such as PQ for "Rec.2100-PQ - Display".
// Thread-safe. Empty `pixels` only check that the config has ACEScg, the
// display and the view. Fails with kNotFound when the config lacks one of
// them. The error names the display and the view. Fails with
// kInvalidArgument when the config cannot convert.
[[nodiscard]] std::expected<void, core::Error> ConvertToDisplay(
    std::string_view display, std::string_view view,
    std::span<std::array<float, 3>> pixels);

}  // namespace umbra::base::bridge::ocio

UMBRA_ASSUME_NONNULL_END
