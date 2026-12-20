// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Solves for the uplift's polynomials, color by color.
// include/umbra/render/backend/spectrum/uplift.h says what they are, and what
// table they fill.
//
// Given a color, the solver seeks the coefficients c whose reflectance looks
// like the color under white light. They are the c that make least
//
//   E(c) = ‖Lab(c) − Lab(color)‖² + ε² ‖c‖²
//
// Here Lab(c) is the CIE 1976 L*a*b* of the reflectance's color. L*a*b* is
// XYZ bent by a cube root. So equal distances look about equally different,
// in the dark and in the light.
//
// Where a surface can look like the color, the first term reaches 0. The
// second term then only picks among nearly equal answers. Near white or
// black, the polynomials run away to infinity. There, coefficients ten times
// larger change nothing that an eye sees. Such coefficients would make the
// table wild between its nodes, and the second term keeps them small. Where no
// surface looks like the color, the first term picks the closest color.
//
// E is a sum of squares. The Gauss-Newton method makes such a sum smaller,
// step by step. It takes the residuals r(c) as linear about c, with their
// Jacobian J. It solves (JᵀJ) δ = −Jᵀr for the step δ. Far from the answer,
// that step may overshoot. So Levenberg and Marquardt add λ times the
// diagonal of JᵀJ, which shortens the step. λ shrinks after a step that
// helps. It grows until a step helps.
//
// The answer depends on the start. Several polynomials may reach the closest
// color. So the solver walks the table along the brightness. Each node starts
// from its neighbor's answer. The walk starts at a middling brightness, where
// every polynomial is tame. It goes from there toward white and toward black.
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

#include "umbra/base/core/safety.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::render::backend::spectrum::build {

// Fills `polynomials`, the 3 · kUpliftPart of the uplift's table. The colors
// are those that `observer` sees under its white.
void SolvePolynomials(
    const std::array<ObserverSample, kObserverSamples>& observer,
    std::span<Coefficients> polynomials);

}  // namespace umbra::render::backend::spectrum::build

UMBRA_ASSUME_NONNULL_END
