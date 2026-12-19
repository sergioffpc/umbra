# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# Benchmarks of the session: a session opened on the scenes that
# forge/bench_scenes.py generates in build/bench/scenes/.

umbra_add_benchmark(
  umbra_render_frontend_session_benchmarks
  SOURCES
  session_benchmark.cc
  DEPENDS
  base::bridge::embree
  base::bridge::ocio
  base::bridge::oidn
  base::bridge::oiio
  base::bridge::opensubdiv
  base::bridge::openvdb
  base::bridge::osl
  base::bridge::usd
  base::core
  base::diagnostic
  base::identity
  base::quantity
  contract::film
  contract::pass
  device::cpu
  device::pipeline
  render::frontend::session)
target_compile_definitions(
  umbra_render_frontend_session_benchmarks
  PRIVATE UMBRA_BENCH_SCENES_DIR="${PROJECT_SOURCE_DIR}/build/bench/scenes")
