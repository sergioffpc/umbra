# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Imath, the math framework, called directly by every module
# (docs/adr/0019-imath-is-the-math-framework.md).
find_package(Imath 3.2 CONFIG REQUIRED)

# Header-only: the shapes of the lights rays meet.
umbra_add_module(light DEPENDS core device math LINK Imath::Imath)
