// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The program that the build runs to compute the spectral tables. umbra reads
// them as it renders (include/umbra/render/backend/spectrum/spectral_tables.h).
// The program writes the bytes of one SpectralTables to the file it is given,
// and the build embeds that file in umbra.
//
//   umbra_make_spectral_tables <file>
//
// How:
//
// 1. Make the observer's table, which also holds the white.
// 2. Solve for the uplift's polynomials, which are sought under that white.
// 3. Write the bytes of both.

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <ios>
#include <print>
#include <span>
#include <vector>

#include "observer_table.h"
#include "umbra/base/core/safety.h"
#include "umbra/render/backend/spectrum/spectral_tables.h"
#include "uplift_solver.h"

int main(int argc, char** const argv) {
  // SAFETY: the C runtime passes argc pointers at argv.
  UMBRA_UNSAFE_BUFFER_BEGIN
  const std::span<const char* const> arguments(argv,
                                               static_cast<std::size_t>(argc));
  UMBRA_UNSAFE_BUFFER_END
  if (arguments.size() != 2) {
    std::println(stderr, "usage: umbra_make_spectral_tables <file>");
    return EXIT_FAILURE;
  }
  // One table, in a container, so its bytes form a span.
  std::vector<umbra::render::backend::spectrum::SpectralTables> tables(1);
  umbra::render::backend::spectrum::SpectralTables& made = tables.front();
  made.observer = umbra::render::backend::spectrum::build::MakeObserver();
  umbra::render::backend::spectrum::build::SolvePolynomials(made.observer,
                                                            made.polynomials);
  std::ofstream file(arguments.back(), std::ios::binary | std::ios::trunc);
  for (const std::byte byte : std::as_bytes(std::span(tables))) {
    file.put(static_cast<char>(byte));
  }
  file.close();
  if (!file) {
    std::println(stderr, "cannot write '{}'", arguments.back());
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
