// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the coordinator node's sends to one render node leave on a thread of
// their own. src/coordinator/run/member_outbox.h says why.
//
// 1. A post queues the message under the lock, and wakes the outbox's
//    thread. The poster never touches the connection.
// 2. The outbox's thread takes the messages one at a time, in order, and
//    sends each outside the lock. While it sends, the message counts as
//    due to go out.
// 3. A send that fails keeps its reason, unless one is kept already, and
//    closes the connection. The coordinator node's thread then finds the
//    connection closed, and gives the render node as lost with that reason.
//    Each message posted after fails at once, on the closed connection.
// 4. Watch looks at how many bytes the connection has written
//    (ProgressWatch, include/umbra/network/protocol/liveness.h). Something
//    may have been due for kSilence with no byte written. Watch then keeps
//    that reason first, and closes the connection. The send under way
//    fails, and keeps no reason of its own.
// 5. AwaitSent waits until the outbox's thread has taken every message
//    posted, and ended its send. A failed send counts as ended.
//    HasSent says the same without waiting.
// 6. As the outbox is destroyed, its thread ends the send under way, drops
//    what is left, and stops.

#include "member_outbox.h"

#include <expected>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "umbra/base/core/error.h"
#include "umbra/base/diagnostic/log.h"
#include "umbra/base/thread/thread_setup.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/transport/connection.h"

namespace umbra::coordinator::run {

MemberOutbox::MemberOutbox(network::transport::Connection& connection,
                           const network::protocol::Clock& clock,
                           std::string name)
    : connection_(&connection),
      name_(std::move(name)),
      progress_(clock),
      sender_([this] { SendPosted(); }) {}

MemberOutbox::~MemberOutbox() {
  {
    const std::scoped_lock lock(mutex_);
    stopping_ = Stopping::kYes;
  }
  changed_.notify_all();
}

void MemberOutbox::Post(Message message) {
  {
    const std::scoped_lock lock(mutex_);
    posted_.push_back(std::move(message));
  }
  changed_.notify_all();
}

void MemberOutbox::AwaitSent() {
  const std::scoped_lock lock(mutex_);
  while ((!posted_.empty() || sending_ == Sending::kYes) &&
         stopping_ == Stopping::kNo) {
    changed_.wait(mutex_);
  }
}

bool MemberOutbox::HasSent() const {
  const std::scoped_lock lock(mutex_);
  return posted_.empty() && sending_ == Sending::kNo;
}

void MemberOutbox::Watch() {
  const std::scoped_lock lock(mutex_);
  const network::protocol::Backlog backlog =
      posted_.empty() && sending_ == Sending::kNo
          ? network::protocol::Backlog::kEmpty
          : network::protocol::Backlog::kPending;
  progress_.Look(backlog, connection_->figures().sent_bytes);
  if (progress_.IsLong() && closed_.empty()) {
    // The reason is kept before the close. The coordinator node's thread
    // may find the connection closed before the send under way fails.
    closed_ = std::format("a send to it made no progress for {} s",
                          network::protocol::kSilence.count());
    connection_->Close();
  }
}

std::string MemberOutbox::WhyClosed() const {
  const std::scoped_lock lock(mutex_);
  return closed_;
}

void MemberOutbox::SendPosted() {
  base::thread::ConfigureThread("outbox");
  while (auto next = AwaitPosted()) {
    Sent((*next)(*connection_));
  }
}

std::optional<MemberOutbox::Message> MemberOutbox::AwaitPosted() {
  const std::scoped_lock lock(mutex_);
  while (posted_.empty() && stopping_ == Stopping::kNo) {
    changed_.wait(mutex_);
  }
  if (stopping_ == Stopping::kYes) {
    return std::nullopt;
  }
  Message next = std::move(posted_.front());
  posted_.pop_front();
  sending_ = Sending::kYes;
  return next;
}

void MemberOutbox::Sent(const std::expected<void, base::core::Error>& sent) {
  {
    const std::scoped_lock lock(mutex_);
    sending_ = Sending::kNo;
    if (!sent.has_value() && closed_.empty()) {
      closed_ = std::format("a send to it failed: {}", sent.error().message());
    }
  }
  changed_.notify_all();
  if (sent.has_value()) {
    return;
  }
  UMBRA_LOG_DEBUG(kCluster, "a message to {} not sent: {}", name_,
                  sent.error().message());
  connection_->Close();
}

}  // namespace umbra::coordinator::run
