# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors

# Header-only: the sampler every device draws its samples from, over
# OpenQMC.
find_package(OpenQMC CONFIG REQUIRED)

umbra_add_module(sampling DEPENDS core LINK OpenQMC::OpenQMC)
