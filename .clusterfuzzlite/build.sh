#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
#
# The build that ClusterFuzzLite's compile runs, as SRC/build.sh, in its
# builder image (.clusterfuzzlite/Dockerfile): python3 -m forge fuzz
# --oss-fuzz, from the checkout in SRC/umbra, which builds the fuzz targets
# of the network parsers (fuzz/) and puts each in OUT with its seed corpus.

cd "${SRC}/umbra" && exec python3 -m forge fuzz --oss-fuzz
