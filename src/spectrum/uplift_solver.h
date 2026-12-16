// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Solves for the uplift's polynomials, color by color; what they are, and the
// table they fill, is in include/umbra/spectrum/uplift.h.
//
// Given a color, the coefficients c are sought whose reflectance, under white
// light, looks like it: those that make least
//
//   E(c) = ‖Lab(c) − Lab(color)‖² + ε² ‖c‖²
//
// where Lab(c) is the CIE 1976 L*a*b* of the reflectance's color. L*a*b* is
// XYZ bent by a cube root, so that equal distances look about equally
// different, in the dark and in the light. Where a surface can look like the
// color, the first term reaches 0, and the second only settles which of
// nearly equal answers is taken: against white or black, whose polynomials
// run away to infinity, coefficients ten times larger change nothing an eye
// sees, and would make the table wild between its nodes. Where none can, the
// first term picks the closest color.
//
// E is a sum of squares, which the Gauss-Newton method makes smaller step by
// step: it takes the residuals r(c) as linear about c, with their Jacobian J,
// and solves (JᵀJ) δ = −Jᵀr for the step δ. Far from the answer that step may
// overshoot, so Levenberg and Marquardt add λ times the diagonal of JᵀJ,
// which shortens it: λ shrinks after a step that helps and grows until one
// does.
//
// The answer found depends on the start, and the closest color may be reached
// by several polynomials. So the table is solved along the brightness, each
// node from its neighbor's answer, from a middling brightness, where every
// polynomial is tame, toward white and toward black.
//
// Sources:
// - Wenzel Jakob and Johannes Hanika, "A Low-Dimensional Function Space for
//   Efficient Spectral Upsampling", Computer Graphics Forum 38(2)
//   (Eurographics), 2019, doi:10.1111/cgf.13626; the residual in L*a*b* and
//   the order the table is solved in.
// - Donald W. Marquardt, "An Algorithm for Least-Squares Estimation of
//   Nonlinear Parameters", Journal of the Society for Industrial and Applied
//   Mathematics 11(2), 1963, doi:10.1137/0111030; the damped step.

#pragma once

#include <array>
#include <span>

#include "umbra/core/safety.h"
#include "umbra/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::spectrum::build {

// Fills `polynomials`, the 3 · kUpliftPart of the uplift's table, for colors
// seen by `observer` under its white.
void SolvePolynomials(
    const std::array<ObserverSample, kObserverSamples>& observer,
    std::span<Coefficients> polynomials);

}  // namespace umbra::spectrum::build

UMBRA_ASSUME_NONNULL_END
