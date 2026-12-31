// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Finds the numbers that turn each color of the uplift's table into a spectrum.
// include/umbra/render/backend/spectrum/uplift.h explains the table, and the
// curve that three coefficients c₂, c₁ and c₀ give. This file owns how the
// coefficients of a color are found, and what CIE L*a*b* is.
//
// The problem. From coefficients to a color, the way is known: draw the curve,
// take it as the reflectance of a surface, light the surface with white, and
// see what color it has. The solver needs the way back, from a color to the
// coefficients, and there is no formula for it. So the solver searches. It
// starts from some coefficients, sees how far their color is from the one it
// wants, moves the coefficients a little so that the color comes closer, and
// starts over.
//
// How far apart two colors are. The search needs one number for that, and it
// should be large when an eye sees a large difference. X, Y and Z do not give
// such a number. An eye tells dark grays apart far better than bright ones. The
// luminances 0.01 and 0.02 look clearly different, and 0.90 and 0.91 look
// almost the same. CIE 1976 L*a*b* corrects this. It takes the cube root of X,
// Y and Z, which spreads the dark values out and presses the bright ones
// together. It then makes three other numbers of them:
//
// - L* is how light the color looks, from 0 for black to 100 for white. The
//   luminances 0.01 and 0.02 have an L* of 9.0 and 15.5. The luminances 0.90
//   and 0.91 have 96.0 and 96.4.
// - a* goes from green, below 0, to red, above 0.
// - b* goes from blue, below 0, to yellow, above 0.
//
// The distance between two colors is that between two points with these three
// coordinates: square the three differences, and add them up. The square root
// is not needed to tell which of two distances is smaller.
//
// The error. The solver looks for the coefficients c that make this number
// least:
//
//   E(c) = ‖Lab(c) − Lab(color)‖² + ε² ‖c‖²
//
// The first term is the squared distance between the color that c gives and the
// wanted one. Where a surface can have the color, it can reach 0. Where no
// surface can, the least error picks the closest color that a surface has.
//
// The second term adds up the squares of the three coefficients, times a very
// small number. It matters near white and near black. There the curve has to
// lie against 1 or against 0, and larger coefficients always bring it a little
// closer. They could grow without end, and coefficients ten times larger would
// change nothing that an eye sees. Neighbors in the table would then hold
// wildly different numbers, and mixing them would give nonsense. The second
// term settles this: among answers that look the same, it picks the smallest
// coefficients.
//
// One step. This is the Gauss-Newton method. The solver has six numbers that it
// wants to be 0, the residuals r: the three differences in L*a*b*, and the
// three coefficients times ε. It also knows how fast each residual changes when
// each coefficient changes a little. That is the Jacobian J, a table with a row
// per residual and a column per coefficient. The solver takes the residuals as
// if they went on changing at that rate, along a straight line, and finds the
// step δ that makes them least.
//
// Here are two steps with one residual and one coefficient. The residual is c²
// − 2, and c starts at 1. The residual is −1. It rises by 2 for each 1 that c
// rises, so half a step brings it to 0, and c becomes 1.5. The residual is not
// a straight line, so it becomes 0.25 and not 0. The next step, at a rate of 3,
// takes c to 1.417. The answer, √2, is 1.414.
//
// Six residuals cannot all reach 0 with three coefficients. The step that makes
// the sum of their squares least is the solution of three equations, the normal
// equations. The sign ᵀ exchanges the rows and the columns of J:
//
//   (JᵀJ) δ = −Jᵀr
//
// Steps that go too far. Far from the answer, the straight line is a bad guess,
// and the step may land on a worse color. So Levenberg and Marquardt damp the
// step. They multiply the diagonal of JᵀJ, the numbers that say how strongly
// each coefficient acts, by 1 + λ. A larger λ makes a shorter step. When a step
// makes the error smaller, the solver takes it, and divides λ by 10. When it
// does not, the solver stays where it is, multiplies λ by 10, and tries again.
//
// Where to start. For a color that no surface has, several curves may come
// equally close, and the start decides which one the search ends at. Neighbors
// in the table should end at similar ones. So the solver goes through the table
// by brightness, and starts each node from the answer of the node before. It
// begins at a dark gray's brightness, where the curve presses neither against 0
// nor against 1 and the coefficients are small. From there it goes up to white,
// and then from the same place down to black.
//
// Sources:
// - Wenzel Jakob and Johannes Hanika, "A Low-Dimensional Function Space for
//   Efficient Spectral Upsampling", Computer Graphics Forum 38(2)
//   (Eurographics), 2019, doi:10.1111/cgf.13626; the residual in L*a*b* and the
//   order the table is solved in.
// - Donald W. Marquardt, "An Algorithm for Least-Squares Estimation of
//   Nonlinear Parameters", Journal of the Society for Industrial and Applied
//   Mathematics 11(2), 1963, doi:10.1137/0111030; the damped step.

#pragma once

#include <array>
#include <span>

#include "umbra/base/core/safety.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum::build {

// Fills `polynomials`, the 3 · kUpliftPart of the uplift's table. A reflectance
// has the color that `observer` sees of it under the white that `observer`
// holds.
void SolvePolynomials(
    const std::array<ObserverSample, kObserverSamples>& observer,
    std::span<Coefficients> polynomials);

}  // namespace umbra::render::backend::spectrum::build

UMBRA_ASSUME_NONNULL_END
