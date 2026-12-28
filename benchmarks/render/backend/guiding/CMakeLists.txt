# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The reader of a guiding field, against Open PGL's own code, which the Open
# PGL bridge calls. The fields are trained from the samples of the reader's
# test support.

umbra_add_benchmark(
  umbra_render_backend_guiding_benchmarks
  SOURCES
  guiding_field_benchmark.cc
  DEPENDS
  base::bridge::openpgl
  base::math
  render::backend::density
  render::backend::guiding)
target_link_libraries(umbra_render_backend_guiding_benchmarks PRIVATE
                      umbra_render_backend_guiding_test_support)
