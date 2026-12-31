// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the uplift's polynomials are solved. See uplift_solver.h.
//
// 1. Weigh the wavelengths. The color of a reflectance is a sum over the
//    wavelengths: those of the observer's table, and those halfway between. The
//    weight of a wavelength is what a surface that reflects all of it adds to
//    X, Y and Z under white. Every solve reads the same weights, so they are
//    computed once. Simpson's rule computes them. It gives the samples of a
//    curve the shares 1, 4, 2, 4, … 4, 1, and is exact for a curve that is a
//    parabola between two wavelengths of the table. The response times the
//    white is one, since each of the two is a straight line there.
// 2. Take each part of the table, and each pair of ratios in it. Solve the
//    nodes from a fifth of the way along the brightness axis up to white. Each
//    node starts from the answer of the one before. Then solve from that first
//    node down to black.
// 3. Each solve repeats damped Gauss-Newton steps. It stops at a step that
//    makes the error smaller by less than a millionth of it. It also stops when
//    no step helps, however short, and after 200 steps.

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

// One wavelength of the sum: its place `across` the visible range, from −1 to
// 1, and what a reflectance of 1 there adds to X, Y and Z under white.
struct Weight {
  double across = 0.0;
  Triple xyz{};
};
// The weights of every wavelength summed.
using Weights = std::array<Weight, kSums>;

// The weights under the white of `observer`.
Weights WeightsOf(
    const std::array<ObserverSample, kObserverSamples>& observer) {
  Weights weights{};
  for (std::size_t index = 0; index < kSums; ++index) {
    const ObserverSample& before = observer.at(index / 2);
    const ObserverSample& after = observer.at((index + 1) / 2);
    // The shares of Simpson's rule: 1, 4, 2, 4, … 4, 1, times a sixth of a
    // step.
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

// A color, in XYZ or in L*a*b*, and how fast it changes with each coefficient.
// That rate is a Jacobian: a row per number of the color, and a column per
// coefficient.
struct Reduced {
  Triple xyz{};
  Matrix change{};
};

// Adds to `reduced` what the observer sees of the reflectance of `coefficients`
// at the wavelength of `weight`, and how that changes with each coefficient.
// The rate is a product of two: how fast the parabola moves with the
// coefficient, which is t², t or 1, and how fast the sigmoid S moves with the
// parabola:
//
//   S'(x) = 1 / (2 (1 + x²)^(3/2))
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

// The color of the reflectance of `coefficients` under white, in XYZ, and how
// fast it changes with each coefficient.
Reduced Reduce(const Weights& weights, const Triple& coefficients) {
  Reduced reduced;
  for (const Weight& weight : weights) {
    AddWavelength(weight, coefficients, reduced);
  }
  return reduced;
}

// The cube root that L*a*b* takes, and its slope. Near 0 the root rises ever
// more steeply, and at 0 its slope would be infinite. So a straight line takes
// its place there.
struct Bent {
  double value;
  double slope;
};

// `ratio`, bent by the cube root. It is a channel of the color over the same
// channel of the white. The line starts below (6/29)³, about 0.009, where it
// meets the root with the same value and the same slope.
Bent Bend(double ratio) {
  constexpr double kDelta = 6.0 / 29.0;
  if (ratio > kDelta * kDelta * kDelta) {
    const double root = std::cbrt(ratio);
    return {.value = root, .slope = 1.0 / (3.0 * root * root)};
  }
  constexpr double kSlope = 1.0 / (3.0 * kDelta * kDelta);
  return {.value = (kSlope * ratio) + (4.0 / 29.0), .slope = kSlope};
}

// `color`, in XYZ, as L*a*b*, and how fast the three numbers change with each
// coefficient. f is the cube root, and each channel is first divided by the
// white's channel:
//
//   L* = 116 f(Y) − 16,   a* = 500 (f(X) − f(Y)),   b* = 200 (f(Y) − f(Z))
//
// The code leaves out the −16, which shifts every color alike, and so changes
// no distance.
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

// ε, how strongly the error pulls the coefficients toward 0.
constexpr double kPull = 1e-2;

// E(c), the error: the squared distance from `lab`, the color of
// `coefficients`, to `target`, plus the pull toward small coefficients.
double ErrorOf(const Triple& lab, const Triple& target,
               const Triple& coefficients) {
  double error = kPull * kPull * Dot(coefficients, coefficients);
  for (std::size_t row = 0; row < lab.size(); ++row) {
    const double residual = lab.at(row) - target.at(row);
    error += residual * residual;
  }
  return error;
}

// The normal equations of one step: JᵀJ, and −Jᵀr. They cover all six
// residuals, the three differences in L*a*b* and the three of the pull, ε times
// a coefficient.
struct NormalEquations {
  Matrix squares{};
  Triple descent{};
};

// Adds one residual to `equations`. `short_by` is what the residual lacks to
// reach its target, and `change` is how fast it changes with each coefficient.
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

// The step that solves `equations`, made shorter by `damping`, the λ of
// Levenberg and Marquardt.
Triple StepOf(NormalEquations equations, double damping) {
  for (std::size_t row = 0; row < equations.squares.size(); ++row) {
    equations.squares.at(row).at(row) *= 1.0 + damping;
  }
  return Solve(equations.squares, equations.descent);
}

// The best coefficients that a solve has found so far, with their color and
// their error.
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

// The value of node `node` of an axis: v from u, as
// include/umbra/render/backend/spectrum/uplift.h spaces the nodes.
double ValueAt(std::size_t node) {
  const double along =
      static_cast<double>(node) / static_cast<double>(kUpliftResolution - 1);
  return along < 0.5 ? 2.0 * along * along
                     : 1.0 - (2.0 * (1.0 - along) * (1.0 - along));
}

// A column of the table: the nodes of one part and one pair of ratios, at every
// brightness. They have one hue, from black up to its brightest.
struct Column {
  // The largest channel, and the nodes of the ratios of the two channels
  // after it.
  std::size_t part;
  std::size_t next;
  std::size_t after;
};

// The color at node `layer` of `column`, in XYZ. The node of brightness 0 is
// black for every pair of ratios, and black has no hue to solve for. So the
// solver takes a very dark color with those ratios instead.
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

// Solves the colors of `column` into `polynomials`, from the first node up to
// white, and then from the first node down to black.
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
