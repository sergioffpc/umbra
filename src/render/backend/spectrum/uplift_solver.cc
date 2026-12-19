// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the uplift's polynomials are solved. See uplift_solver.h.
//
// 1. Weigh the wavelengths. The wavelengths are the observer's samples and
//    those halfway between. A wavelength's weight is what a reflectance of 1
//    there adds to the color in XYZ, under white. Simpson's rule computes the
//    weights. It integrates the product of the response and the white
//    exactly.
// 2. Take each part of the table and each pair of ratios. Solve the nodes
//    from a fifth of the way along the brightness axis up to white. Each node
//    starts from the last. Then solve from there down to black.
// 3. Each solve repeats damped Gauss-Newton steps. It stops when the error no
//    longer falls by a millionth.

#include "uplift_solver.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <span>

#include "linear_solve.h"
#include "umbra/base/colorimetry/color.h"
#include "umbra/base/colorimetry/colorimetry.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"

namespace umbra::render::backend::spectrum::build {
namespace {

// The number of wavelengths that a reflectance is summed at: the observer's,
// and those halfway between.
constexpr std::size_t kSums = (2 * kObserverSamples) - 1;

// What a reflectance of 1 at one wavelength adds to X, Y and Z under white.
// It also holds where the wavelength lies, from −1 to 1.
struct Weight {
  double across = 0.0;
  Triple xyz{};
};
// The weights of every wavelength summed.
using Weights = std::array<Weight, kSums>;

// The weights of `observer`'s white.
Weights WeightsOf(
    const std::array<ObserverSample, kObserverSamples>& observer) {
  Weights weights{};
  for (std::size_t index = 0; index < kSums; ++index) {
    const ObserverSample& before = observer.at(index / 2);
    const ObserverSample& after = observer.at((index + 1) / 2);
    // Simpson's rule weighs the samples 1, 4, 2, 4, … 4, 1, times a sixth of
    // a step.
    const double inner = index % 2 == 1 ? 4.0 : 2.0;
    const double share = index == 0 || index + 1 == kSums ? 1.0 : inner;
    const auto middle = [](float left, float right) {
      return 0.5 * (static_cast<double>(left) + static_cast<double>(right));
    };
    const double light = share / 6.0 *
                         static_cast<double>(kObserverStep.Value()) *
                         middle(before.white, after.white);
    weights.at(index) = {
        .across = (2.0 * static_cast<double>(index) / (kSums - 1)) - 1.0,
        .xyz =
            {
                light * middle(before.x, after.x),
                light * middle(before.y, after.y),
                light * middle(before.z, after.z),
            },
    };
  }
  return weights;
}

// A color in XYZ, and how it changes with each coefficient. The Jacobian has a
// row per channel and a column per coefficient.
struct Reduced {
  Triple xyz{};
  Matrix change{};
};

// Adds to `reduced` what the reflectance of `coefficients` sends the observer
// at the wavelength of `weight`. It also adds how that changes with each
// coefficient. The sigmoid's slope is S'(x) = 1 / (2 (1 + x²)^(3/2)).
void AddWavelength(const Weight& weight, const Triple& coefficients,
                   Reduced& reduced) {
  const Triple powers = {weight.across * weight.across, weight.across, 1.0};
  const double bent = Dot(coefficients, powers);
  const double shrink = 1.0 / std::sqrt(1.0 + (bent * bent));
  const double reflectance = 0.5 + (0.5 * bent * shrink);
  const double slope = 0.5 * shrink * shrink * shrink;
  for (std::size_t row = 0; row < powers.size(); ++row) {
    const double light = weight.xyz.at(row);
    reduced.xyz.at(row) += light * reflectance;
    for (std::size_t column = 0; column < powers.size(); ++column) {
      reduced.change.at(row).at(column) += light * slope * powers.at(column);
    }
  }
}

// The color under white of the reflectance of `coefficients`, and the
// color's Jacobian.
Reduced Reduce(const Weights& weights, const Triple& coefficients) {
  Reduced reduced;
  for (const Weight& weight : weights) {
    AddWavelength(weight, coefficients, reduced);
  }
  return reduced;
}

// The cube root of L*a*b*, and its slope. Near 0 the root's slope would be
// infinite, so a line takes its place there.
struct Bent {
  double value;
  double slope;
};

// `ratio`, a channel over the white's channel, bent.
Bent Bend(double ratio) {
  constexpr double kDelta = 6.0 / 29.0;
  if (ratio > kDelta * kDelta * kDelta) {
    const double root = std::cbrt(ratio);
    return {.value = root, .slope = 1.0 / (3.0 * root * root)};
  }
  constexpr double kSlope = 1.0 / (3.0 * kDelta * kDelta);
  return {.value = (kSlope * ratio) + (4.0 / 29.0), .slope = kSlope};
}

// `color` in L*a*b*, with its Jacobian carried through. Each channel is
// divided by the white's channel:
//
//   L* = 116 f(Y) − 16,   a* = 500 (f(X) − f(Y)),   b* = 200 (f(Y) − f(Z))
Reduced ToLab(const Reduced& color) {
  std::array<Bent, 3> bent{};
  Matrix change{};
  for (std::size_t row = 0; row < bent.size(); ++row) {
    const auto white =
        static_cast<double>(base::colorimetry::kAcescgWhite.xyz.at(row));
    bent.at(row) = Bend(color.xyz.at(row) / white);
    for (std::size_t column = 0; column < bent.size(); ++column) {
      change.at(row).at(column) =
          bent.at(row).slope / white * color.change.at(row).at(column);
    }
  }
  constexpr Matrix kToLab = {
      {
          {0.0, 116.0, 0.0},
          {500.0, -500.0, 0.0},
          {0.0, 200.0, -200.0},
      },
  };
  Reduced lab;
  lab.xyz = Times(kToLab, {
                              std::get<0>(bent).value,
                              std::get<1>(bent).value,
                              std::get<2>(bent).value,
                          });
  for (std::size_t column = 0; column < bent.size(); ++column) {
    const Triple moved = Times(kToLab, {
                                           std::get<0>(change).at(column),
                                           std::get<1>(change).at(column),
                                           std::get<2>(change).at(column),
                                       });
    for (std::size_t row = 0; row < bent.size(); ++row) {
      lab.change.at(row).at(column) = moved.at(row);
    }
  }
  return lab;
}

// ε, the pull toward small coefficients.
constexpr double kPull = 1e-2;

// E(c): how far `lab`, the color of `coefficients`, lies from `target`.
double ErrorOf(const Triple& lab, const Triple& target,
               const Triple& coefficients) {
  double error = kPull * kPull * Dot(coefficients, coefficients);
  for (std::size_t row = 0; row < lab.size(); ++row) {
    const double residual = lab.at(row) - target.at(row);
    error += residual * residual;
  }
  return error;
}

// The normal equations of one step: JᵀJ and −Jᵀr. The pull's residuals ε c
// are among them.
struct NormalEquations {
  Matrix squares{};
  Triple descent{};
};

// Adds to `equations` a residual that is still `short_by` of its target. The
// residual changes as `change` with the coefficients.
void AddResidual(double short_by, const Triple& change,
                 NormalEquations& equations) {
  for (std::size_t row = 0; row < change.size(); ++row) {
    equations.descent.at(row) += change.at(row) * short_by;
    for (std::size_t column = 0; column < change.size(); ++column) {
      equations.squares.at(row).at(column) +=
          change.at(row) * change.at(column);
    }
  }
}

// The normal equations at `coefficients`, whose color is `lab`, toward
// `target`.
NormalEquations EquationsOf(const Reduced& lab, const Triple& target,
                            const Triple& coefficients) {
  NormalEquations equations;
  for (std::size_t index = 0; index < target.size(); ++index) {
    Triple pull{};
    pull.at(index) = kPull;
    AddResidual(-kPull * coefficients.at(index), pull, equations);
    AddResidual(target.at(index) - lab.xyz.at(index), lab.change.at(index),
                equations);
  }
  return equations;
}

// The step that solves `equations`, damped by `damping`.
Triple StepOf(NormalEquations equations, double damping) {
  for (std::size_t row = 0; row < equations.squares.size(); ++row) {
    equations.squares.at(row).at(row) *= 1.0 + damping;
  }
  return Solve(equations.squares, equations.descent);
}

// The answer so far of one solve.
struct Answer {
  Triple coefficients{};
  Reduced lab;
  double error = 0.0;
};

// The answer that `coefficients` give, for `target` in L*a*b*.
Answer AnswerOf(const Weights& weights, const Triple& target,
                const Triple& coefficients) {
  Answer answer{
      .coefficients = coefficients,
      .lab = ToLab(Reduce(weights, coefficients)),
  };
  answer.error = ErrorOf(answer.lab.xyz, target, coefficients);
  return answer;
}

// The coefficients whose reflectance looks most like `color`, in XYZ. The
// search starts from `start`.
Triple SolveColor(const Weights& weights, const Triple& color,
                  const Triple& start) {
  constexpr int kMostSteps = 200;
  constexpr double kEnough = 1e-6;
  constexpr double kMostDamping = 1e12;
  const Triple target = ToLab({.xyz = color}).xyz;
  Answer answer = AnswerOf(weights, target, start);
  double damping = 1e-3;
  for (int step = 0; step < kMostSteps && damping < kMostDamping; ++step) {
    const Triple move =
        StepOf(EquationsOf(answer.lab, target, answer.coefficients), damping);
    Triple moved = answer.coefficients;
    for (std::size_t index = 0; index < moved.size(); ++index) {
      moved.at(index) += move.at(index);
    }
    const Answer tried = AnswerOf(weights, target, moved);
    if (!(tried.error < answer.error)) {
      damping *= 10.0;
      continue;
    }
    const bool settled = answer.error - tried.error < kEnough * answer.error;
    answer = tried;
    damping *= 0.1;
    if (settled) {
      break;
    }
  }
  return answer.coefficients;
}

// The value of node `node` of an axis. It inverts the map that
// include/umbra/render/backend/spectrum/uplift.h reads the axis by.
double ValueAt(std::size_t node) {
  const double along =
      static_cast<double>(node) / static_cast<double>(kUpliftResolution - 1);
  return along < 0.5 ? 2.0 * along * along
                     : 1.0 - (2.0 * (1.0 - along) * (1.0 - along));
}

// A column of the table: the colors of one part and one pair of ratios, at
// every brightness.
struct Column {
  // The largest channel, and the nodes of the ratios of the two channels
  // after it.
  std::size_t part;
  std::size_t next;
  std::size_t after;
};

// The color at node `layer` of `column`, in XYZ. No spectrum tells the ratios
// of black. So black is taken as the darkest color that has the ratios.
Triple ColorAt(const Column& column, std::size_t layer) {
  constexpr double kDarkest = 1e-5;
  const double largest = std::fmax(ValueAt(layer), kDarkest);
  base::colorimetry::Color color;
  color.rgb.at(column.part) = static_cast<float>(largest);
  color.rgb.at((column.part + 1) % 3) =
      static_cast<float>(largest * ValueAt(column.next));
  color.rgb.at((column.part + 2) % 3) =
      static_cast<float>(largest * ValueAt(column.after));
  const std::array<float, 3> xyz = base::colorimetry::ToXyz(color).xyz;
  return {
      static_cast<double>(std::get<0>(xyz)),
      static_cast<double>(std::get<1>(xyz)),
      static_cast<double>(std::get<2>(xyz)),
  };
}

// Solves the colors of `column` into `polynomials`.
void SolveColumn(const Weights& weights, const Column& column,
                 std::span<Coefficients> polynomials) {
  const auto solve = [&](std::size_t layer, const Triple& start) {
    const Triple found = SolveColor(weights, ColorAt(column, layer), start);
    const std::size_t index =
        (((((column.part * kUpliftResolution) + layer) * kUpliftResolution) +
          column.after) *
         kUpliftResolution) +
        column.next;
    polynomials.subspan(index, 1).front() = {
        static_cast<float>(std::get<0>(found)),
        static_cast<float>(std::get<1>(found)),
        static_cast<float>(std::get<2>(found)),
    };
    return found;
  };
  constexpr std::size_t kFirst = kUpliftResolution / 5;
  const Triple first = solve(kFirst, {});
  Triple last = first;
  for (std::size_t layer = kFirst + 1; layer < kUpliftResolution; ++layer) {
    last = solve(layer, last);
  }
  last = first;
  for (std::size_t layer = kFirst; layer > 0; --layer) {
    last = solve(layer - 1, last);
  }
}

}  // namespace

void SolvePolynomials(
    const std::array<ObserverSample, kObserverSamples>& observer,
    std::span<Coefficients> polynomials) {
  UMBRA_ASSERT(polynomials.size() == 3 * kUpliftPart,
               "the program solves the table it writes, whole");
  const Weights weights = WeightsOf(observer);
  constexpr std::size_t kColumns = kUpliftResolution * kUpliftResolution;
  for (std::size_t column = 0; column < 3 * kColumns; ++column) {
    SolveColumn(weights,
                {
                    .part = column / kColumns,
                    .next = column % kUpliftResolution,
                    .after = (column % kColumns) / kUpliftResolution,
                },
                polynomials);
  }
}

}  // namespace umbra::render::backend::spectrum::build
