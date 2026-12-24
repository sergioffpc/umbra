// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// How the messages to one render node leave on a thread of their own.
// src/coordinator/run/member_outbox.h says why.
//
// 1. Post puts the message in the queue under the lock, and wakes the outbox's
//    thread.
// 2. The outbox's thread takes the messages one at a time. It sends without the
//    lock, so that Post never waits for a send.
// 3. When a send fails, the outbox keeps the reason and closes the connection.
//    The coordinator node's thread finds the connection closed, and gives the
//    render node as lost for that reason. The messages posted after that fail
//    too.
// 4. Watch asks the connection how many bytes it has written. When something
//    has been due for more than kSilence with no byte written, Watch keeps that
//    reason first, and then closes the connection. The send under way then
//    fails. Its own reason is not kept, since there is one already.
// 5. AwaitSent waits until the queue is empty and no send is under way. A send
//    that failed counts as done.
// 6. The destructor lets the send under way end. The messages still in the
//    queue are dropped.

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
