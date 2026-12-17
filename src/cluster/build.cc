// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The build of this umbra, as its greetings carry it: the version and the
// commit that core reports. ThisBuild has a file of its own, apart from
// transport.cc. The fuzz target of the handshake (fuzz/CMakeLists.txt)
// compiles transport.cc without core's version. It then links without
// ThisBuild.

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
