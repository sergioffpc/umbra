// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The build of this umbra, as its greetings carry it: its version and its
// commit, as core reports them. It has a file of its own, apart from
// transport.cc, so that the fuzz target of the handshake (fuzz/CMakeLists.txt),
// which compiles transport.cc without core's version, links without it.

#include <string>

#include "umbra/cluster/transport.h"
#include "umbra/core/build_info.h"
#include "umbra/core/version.h"

namespace umbra::cluster {

Build ThisBuild() {
  return {
      .version = std::string(core::Version()),
      .commit = std::string(core::GetBuildInfo().commit),
  };
}

}  // namespace umbra::cluster
