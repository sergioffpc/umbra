# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, the math framework, called directly by every module
# (docs/adr/0019-imath-is-the-math-framework.md).
find_package(Imath 3.2 CONFIG REQUIRED)

# Header-only: the pixel filter and the accumulation of a device's film.
umbra_add_module(film DEPENDS core device LINK Imath::Imath)
