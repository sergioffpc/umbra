// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The thread that looks for a cancel before the first frame. cancel_watch.h
// says why there is one. It looks, sleeps for kCancelLookInterval, and looks
// again, until it is asked to stop.

#include "cancel_watch.h"

#include <stop_token>
#include <thread>

#include "umbra/base/thread/thread_setup.h"
#include "umbra/coordinator/checkpoint/checkpoint.h"
#include "umbra/coordinator/run/cancel_confirmation.h"
#include "umbra/network/protocol/liveness.h"

namespace umbra::coordinator::run {

CancelWatch::CancelWatch(checkpoint::RunControl& control,
                         CancelConfirmation& confirmation,
                         const network::protocol::Clock& clock)
    : thread_([&control, &confirmation, &clock](const std::stop_token& stop) {
        base::thread::ConfigureThread("cancel watch");
        while (!stop.stop_requested()) {
          confirmation.Look(control, clock());
          std::this_thread::sleep_for(kCancelLookInterval);
        }
      }) {}

}  // namespace umbra::coordinator::run
