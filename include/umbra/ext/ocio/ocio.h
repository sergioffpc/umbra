// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The bridge to OpenColorIO, umbra's color management: its diagnostics go to
// umbra's log as the ocio component, and the process's current config is the
// one $OCIO names or, without it, OpenColorIO's built-in ACES
// computer-graphics (CG) config, ocio://cg-config-latest: the newest one
// the OpenColorIO release ships, with ACEScg and the scene-linear and
// texture color spaces scenes are authored in.
// ACEScg is the reference color space
// (docs/adr/0007-spectral-rendering-from-acescg.md). This file owns color
// spaces, the reference color space and the transforms between them.
//
// An RGB triple means a color only within a color space, which fixes three
// things. Its primaries: the colors of pure red, green and blue, given by
// their CIE 1931 chromaticities (x, y), the coordinates of a color's hue
// and saturation without its brightness. Its white point: the
// chromaticity of (1, 1, 1). Its transfer function: how the stored values
// relate to light. A scene-linear space stores values proportional to the
// light (radiance, the flux a ray carries per unit projected area and
// solid angle, in W/(m²·sr), see src/delegate/light.h; or reflectance), so
// that adding light adds values; an encoded one, such as sRGB, stores values
// through a curve that spends its precision where the eye is most sensitive.
// sRGB decodes a value V ∈ [0, 1] into a linear L = V / 12.92 for V ≤ 0.04045,
// and L = ((V + 0.055) / 1.055)²·⁴ above; its primaries are Rec.709's, red
// (0.64, 0.33), green (0.30, 0.60) and blue (0.15, 0.06), and its white is
// D65, (0.3127, 0.3290). A raw space is no color at all (normals,
// roughness, masks): its values are not converted.
//
// A renderer computes in a linear space because light is linear. The
// radiance reaching a point is the sum of the radiance each light and each
// surface sends it; a surface reflects the radiance it receives scaled by
// its reflectance; a pixel is the mean of its samples. Sums, products and
// means give the right light only on values proportional to it. On encoded
// values they do not: the sRGB value 0.5 decodes to 0.214, about a fifth of
// the light of 1.0, not half, so a mean of encoded samples, a filtered
// texture or a light added to an encoded color would come out too dark or
// too bright. Every encoded value is therefore decoded before any
// arithmetic touches it.
//
// A renderer also computes in one space, because the same triple names
// different colors in spaces of different primaries. The pure red of sRGB,
// (1, 0, 0), is about (0.61, 0.07, 0.02) in ACEScg, whose own (1, 0, 0) is a
// far more saturated red. Adding or multiplying a triple of one space with
// a triple of another mixes two different meanings of red, green and blue,
// and the result is no color either space would give. Every color is
// therefore converted into the one space the renderer computes in, as soon
// as it is read.
//
// Between two linear spaces a color converts by a 3 × 3 matrix: each space
// has a matrix M that takes its RGB to CIE XYZ, built from its primaries
// and white point, and RGB_dst = M_dst⁻¹ · A · M_src · RGB_src, with A a
// chromatic adaptation that maps one white point onto the other, as the eye
// adapts to the light's white. An encoded space is first decoded by its
// transfer function. OpenColorIO builds these transforms from its config,
// which names each color space (with aliases, such as "lin_rec709_scene"
// or "srgb_texture") and how it reaches the config's own reference.
//
// umbra computes every color in one space, ACEScg: the color space of all
// render data and of every texel once read. It is linear; its primaries,
// ACES's AP1, are red (0.713, 0.293), green (0.165, 0.830) and blue
// (0.128, 0.044), a gamut much wider than Rec.709's that holds the colors
// scenes are authored in; its white is the ACES white point,
// (0.32168, 0.33767), near D60. A color value is converted into it as the
// render delegate syncs it; a texture keeps its file and the name of its
// color space, and its texels convert as they are read. ACEScg is the
// reference color space colors are held in; how a color becomes a
// spectrum is decided in docs/adr/0007-spectral-rendering-from-acescg.md.
//
// A display shows none of this as it is. Its light is limited, its gamut
// narrower than ACEScg's, and its signal encoded by a transfer function of
// its own, while a scene's light spans many more stops than any display.
// OpenColorIO's config names displays, each with views: a view is the
// rendering that maps scene-linear light onto a display, compressing its
// range by a tone scale and its gamut into the display's, so that an image
// looks on that display as the scene would to an eye adapted to it. umbra's
// movies are made through such a view
// (docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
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

#ifndef UMBRA_EXT_OCIO_OCIO_H_
#define UMBRA_EXT_OCIO_OCIO_H_

#include <Imath/ImathVec.h>

#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "umbra/core/error.h"
#include "umbra/core/safety.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::ext::ocio {

// Initializes OpenColorIO for the process: routes its messages into umbra's
// log at the ocio component's threshold, loads and validates the config, and
// logs the versions at debug. Call it once at startup, after
// core::ConfigureLogging. Fails with kUnavailable when the config cannot be
// loaded or is invalid.
[[nodiscard]] std::expected<void, core::Error> Initialize();

// The current config, as two processes compare it.
struct ConfigText {
  // Where it was read from: $OCIO's value, or the built-in config's URI
  // when $OCIO is unset or empty.
  std::string source;
  // Its text, as OpenColorIO writes it: the same for the same config,
  // wherever its file lies.
  std::string text;
};

// The current config of the process, as ConfigText holds it. Fails with
// kUnavailable when OpenColorIO cannot load or write it.
[[nodiscard]] std::expected<ConfigText, core::Error> CurrentConfig();

// The name in the current config of the color space named, or aliased,
// `name` ("srgb_texture" gives "sRGB Encoded Rec.709 (sRGB)" in the
// built-in config). Fails with kNotFound when the config has no such color
// space, and kUnavailable when OpenColorIO fails.
[[nodiscard]] std::expected<std::string, core::Error> ColorSpaceName(
    std::string_view name);

// Converts `rgb`, RGB triples one after another, in place, from the color
// space named, or aliased, `color_space` into ACEScg. Thread-safe. Fails
// with kNotFound when the config has no such color space or no ACEScg, and
// kInvalidArgument when `rgb` is not whole triples or the config cannot
// convert one into the other.
[[nodiscard]] std::expected<void, core::Error> ConvertToAcescg(
    std::string_view color_space, std::span<float> rgb);

// Converts `pixels`, ACEScg colors, in place, into the signal of the display
// named `display` of the current config, through its view named `view`: the
// view's look and tone scale map the scene's light to the display's, which
// encodes it as the display expects (PQ for "Rec.2100-PQ - Display").
// Thread-safe. Empty `pixels` only check that the config can convert. Fails
// with kNotFound when the config has no ACEScg, no such display or no such view
// of it, naming both, and with kInvalidArgument when the config cannot convert.
[[nodiscard]] std::expected<void, core::Error> ConvertToDisplay(
    std::string_view display, std::string_view view,
    std::span<Imath::V3f> pixels);

}  // namespace umbra::ext::ocio

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_EXT_OCIO_OCIO_H_
