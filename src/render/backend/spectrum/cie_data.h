// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The curves that the spectral tables are computed from, as the CIE, the
// international body for light and color, publishes them. They run from 360 to
// 830 nm, with a value every 5 nm:
//
// - the three color-matching functions of the 1931 2° standard observer, which
//   say how an eye responds to each wavelength;
// - the three components of daylight, which are added up in different amounts
//   to give the daylight of any hour.
//
// include/umbra/render/backend/spectrum/observer.h owns what they are and how
// they are used. Only the build's own program reads them
// (make_spectral_tables.cc).
//
// The numbers come from pbrt-v4, src/pbrt/util/spectrum.cpp. They are every
// fifth sample of its 1 nm observer:
//
//   pbrt is Copyright(c) 1998-2020 Matt Pharr, Wenzel Jakob, and Greg
//   Humphreys. The pbrt source code is licensed under the Apache License,
//   Version 2.0. SPDX: Apache-2.0
//
// Sources:
// - Commission Internationale de l'Éclairage, "Colorimetry", CIE 015:2018, 4th
//   edition, doi:10.25039/TR.015.2018; the curves.
// - Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering:
//   From Theory to Implementation", 4th edition, 2023, and its renderer,
//   https://github.com/mmp/pbrt-v4; the numbers.

#pragma once

#include <array>

#include "umbra/base/core/safety.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum::build {

// A curve at each wavelength of the observer's table.
using Curve = std::array<double, kObserverSamples>;

// NOLINTBEGIN(modernize-use-std-numbers): measured curves, some of whose
// samples lie near a constant of mathematics by chance.

// x̄(λ): how much light of each wavelength adds to X.
inline constexpr Curve kObserverX = {
    0.0001299,      0.0002321,      0.0004149,      0.0007416,
    0.001368,       0.002236,       0.004243,       0.00765,
    0.01431,        0.02319,        0.04351,        0.07763,
    0.13438,        0.21477,        0.2839,         0.3285,
    0.34828,        0.34806,        0.3362,         0.3187,
    0.2908,         0.2511,         0.19536,        0.1421,
    0.09564,        0.05795001,     0.03201,        0.0147,
    0.0049,         0.0024,         0.0093,         0.0291,
    0.06327,        0.1096,         0.1655,         0.2257499,
    0.2904,         0.3597,         0.4334499,      0.5120501,
    0.5945,         0.6784,         0.7621,         0.8425,
    0.9163,         0.9786,         1.0263,         1.0567,
    1.0622,         1.0456,         1.0026,         0.9384,
    0.8544499,      0.7514,         0.6424,         0.5419,
    0.4479,         0.3608,         0.2835,         0.2187,
    0.1649,         0.1212,         0.0874,         0.0636,
    0.04677,        0.0329,         0.0227,         0.01584,
    0.01135916,     0.008110916,    0.005790346,    0.004109457,
    0.002899327,    0.00204919,     0.001439971,    0.0009999493,
    0.0006900786,   0.0004760213,   0.0003323011,   0.0002348261,
    0.0001661505,   0.000117413,    0.00008307527,  0.00005870652,
    0.00004150994,  0.00002935326,  0.00002067383,  0.00001455977,
    0.00001025398,  0.000007221456, 0.000005085868, 0.000003581652,
    0.000002522525, 0.000001776509, 0.000001251141,
};

// ȳ(λ): how much light of each wavelength adds to Y. It is also how bright an
// eye finds each wavelength, the luminous efficiency.
inline constexpr Curve kObserverY = {
    0.000003917,  0.000006965,  0.00001239,    0.00002202,    0.000039,
    0.000064,     0.00012,      0.000217,      0.000396,      0.00064,
    0.00121,      0.00218,      0.004,         0.0073,        0.0116,
    0.01684,      0.023,        0.0298,        0.038,         0.048,
    0.06,         0.0739,       0.09098,       0.1126,        0.13902,
    0.1693,       0.20802,      0.2586,        0.323,         0.4073,
    0.503,        0.6082,       0.71,          0.7932,        0.862,
    0.9148501,    0.954,        0.9803,        0.9949501,     1.0,
    0.995,        0.9786,       0.952,         0.9154,        0.87,
    0.8163,       0.757,        0.6949,        0.631,         0.5668,
    0.503,        0.4412,       0.381,         0.321,         0.265,
    0.217,        0.175,        0.1382,        0.107,         0.0816,
    0.061,        0.04458,      0.032,         0.0232,        0.017,
    0.01192,      0.00821,      0.005723,      0.004102,      0.002929,
    0.002091,     0.001484,     0.001047,      0.00074,       0.00052,
    0.0003611,    0.0002492,    0.0001719,     0.00012,       0.0000848,
    0.00006,      0.0000424,    0.00003,       0.0000212,     0.00001499,
    0.0000106,    0.0000074657, 0.0000052578,  0.0000037029,  0.0000026078,
    0.0000018366, 0.0000012934, 0.00000091093, 0.00000064153, 0.00000045181,
};

// z̄(λ): how much light of each wavelength adds to Z.
inline constexpr Curve kObserverZ = {
    0.0006061,  0.001086,    0.001946,   0.003486,    0.006450001,
    0.01054999, 0.02005001,  0.03621,    0.06785001,  0.1102,
    0.2074,     0.3713,      0.6456,     1.0390501,   1.3856,
    1.62296,    1.74706,     1.7826,     1.77211,     1.7441,
    1.6692,     1.5281,      1.28764,    1.0419,      0.8129501,
    0.6162,     0.46518,     0.3533,     0.272,       0.2123,
    0.1582,     0.1117,      0.07824999, 0.05725001,  0.04216,
    0.02984,    0.0203,      0.0134,     0.008749999, 0.005749999,
    0.0039,     0.002749999, 0.0021,     0.0018,      0.001650001,
    0.0014,     0.0011,      0.001,      0.0008,      0.0006,
    0.00034,    0.00024,     0.00019,    0.0001,      0.00004999999,
    0.00003,    0.00002,     0.00001,    0.0,         0.0,
    0.0,        0.0,         0.0,        0.0,         0.0,
    0.0,        0.0,         0.0,        0.0,         0.0,
    0.0,        0.0,         0.0,        0.0,         0.0,
    0.0,        0.0,         0.0,        0.0,         0.0,
    0.0,        0.0,         0.0,        0.0,         0.0,
    0.0,        0.0,         0.0,        0.0,         0.0,
    0.0,        0.0,         0.0,        0.0,         0.0,
};

// S₀(λ), the mean of daylight.
inline constexpr Curve kDaylightMean = {
    61.5,  65.15,  68.8,  66.1,   63.4,  64.6,   65.8,  80.3,   94.8,  99.8,
    104.8, 105.35, 105.9, 101.35, 96.8,  105.35, 113.9, 119.75, 125.6, 125.55,
    125.5, 123.4,  121.3, 121.3,  121.3, 117.4,  113.5, 113.3,  113.1, 111.95,
    110.8, 108.65, 106.5, 107.65, 108.8, 107.05, 105.3, 104.85, 104.4, 102.2,
    100.0, 98.0,   96.0,  95.55,  95.1,  92.1,   89.1,  89.8,   90.5,  90.4,
    90.3,  89.35,  88.4,  86.2,   84.0,  84.55,  85.1,  83.5,   81.9,  82.25,
    82.6,  83.75,  84.9,  83.1,   81.3,  76.6,   71.9,  73.1,   74.3,  75.35,
    76.4,  69.85,  63.3,  67.5,   71.7,  74.35,  77.0,  71.1,   65.2,  56.45,
    47.7,  58.15,  68.6,  66.8,   65.0,  65.5,   66.0,  63.5,   61.0,  57.15,
    53.3,  56.1,   58.9,  60.4,   61.9,
};

// S₁(λ), the first correction of daylight, between blue and yellow.
inline constexpr Curve kDaylightBlueYellow = {
    38.0,  40.2,   42.4,  40.45, 38.5,  36.75, 35.0,  39.2,   43.4,  44.85,
    46.3,  45.1,   43.9,  40.5,  37.1,  36.9,  36.7,  36.3,   35.9,  34.25,
    32.6,  30.25,  27.9,  26.1,  24.3,  22.2,  20.1,  18.15,  16.2,  14.7,
    13.2,  10.9,   8.6,   7.35,  6.1,   5.15,  4.2,   3.05,   1.9,   0.95,
    0.0,   -0.8,   -1.6,  -2.55, -3.5,  -3.5,  -3.5,  -4.65,  -5.8,  -6.5,
    -7.2,  -7.9,   -8.6,  -9.05, -9.5,  -10.2, -10.9, -10.8,  -10.7, -11.35,
    -12.0, -13.0,  -14.0, -13.8, -13.6, -12.8, -12.0, -12.65, -13.3, -13.1,
    -12.9, -11.75, -10.6, -11.1, -11.6, -11.9, -12.2, -11.2,  -10.2, -9.0,
    -7.8,  -9.5,   -11.2, -10.8, -10.4, -10.5, -10.6, -10.15, -9.7,  -9.0,
    -8.3,  -8.8,   -9.3,  -9.55, -9.8,
};

// S₂(λ), the second correction of daylight, between pink and green.
inline constexpr Curve kDaylightPinkGreen = {
    5.3,  5.7,   6.1,  4.55,  3.0,  2.1,   1.2,  0.05,  -1.1, -0.8, -0.5, -0.6,
    -0.7, -0.95, -1.2, -1.9,  -2.6, -2.75, -2.9, -2.85, -2.8, -2.7, -2.6, -2.6,
    -2.6, -2.2,  -1.8, -1.65, -1.5, -1.4,  -1.3, -1.25, -1.2, -1.1, -1.0, -0.75,
    -0.5, -0.4,  -0.3, -0.15, 0.0,  0.1,   0.2,  0.35,  0.5,  1.3,  2.1,  2.65,
    3.2,  3.65,  4.1,  4.4,   4.7,  4.9,   5.1,  5.9,   6.7,  7.0,  7.3,  7.95,
    8.6,  9.2,   9.8,  10.0,  10.2, 9.25,  8.3,  8.95,  9.6,  9.05, 8.5,  7.75,
    7.0,  7.3,   7.6,  7.8,   8.0,  7.35,  6.7,  5.95,  5.2,  6.3,  7.4,  7.1,
    6.8,  6.9,   7.0,  6.7,   6.4,  5.95,  5.5,  5.8,   6.1,  6.3,  6.5,
};

// NOLINTEND(modernize-use-std-numbers)

}  // namespace umbra::render::backend::spectrum::build

UMBRA_ASSUME_NONNULL_END
