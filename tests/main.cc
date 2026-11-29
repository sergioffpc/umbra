// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Entry point of every test executable (see umbra_add_test): runs the
// GoogleTest cases linked into it on a main thread whose floating-point
// state is the one umbra renders with, so that a test sees the results a
// render computes. Subnormal flushing: see
// include/umbra/core/floating_point.h.

#include <gtest/gtest.h>

#include "umbra/core/floating_point.h"

int main(int argc, char** argv) {
  // Before any test runs: a value that underflows must flush to zero here as
  // it does in a render, or a test could pass on results a render never gets.
  umbra::core::ConfigureThreadFloatingPoint();
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
