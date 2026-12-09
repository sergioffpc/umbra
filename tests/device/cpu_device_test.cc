// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// Tests of how a CPU device words Embree's failure to build a BVH (see
// include/umbra/device/cpu/cpu_device.h): out of memory has the device sit
// out the rest of the run, anything else stops it. The base color a
// render gives what a ray meets is tested through a render, by
// tests/delegate/session_test.cc.

#include <embree4/rtcore_device.h>
#include <gtest/gtest.h>

#include "umbra/core/error.h"
#include "umbra/ext/embree/errors.h"

namespace umbra::device::cpu {
namespace {

// Embree out of memory is kResourceExhausted, which has the device sit out
// the rest of the run; any other failure of a build is kUnavailable, which
// stops the render.
TEST(EmbreeBuildErrorTest, OutOfMemoryIsResourceExhausted) {
  EXPECT_EQ(ext::embree::BuildError(RTC_ERROR_OUT_OF_MEMORY, "a light").code(),
            core::ErrorCode::kResourceExhausted);
  EXPECT_EQ(
      ext::embree::BuildError(RTC_ERROR_INVALID_OPERATION, "a light").code(),
      core::ErrorCode::kUnavailable);
}

}  // namespace
}  // namespace umbra::device::cpu
