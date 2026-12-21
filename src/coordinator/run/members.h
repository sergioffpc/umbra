// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render nodes of a run, as the coordinator node holds them. A joining
// render node has been sent the run, and is opening the stage. An accepted
// render node renders. include/umbra/coordinator/run/coordinator_node.h says
// what joining is, and why the coordinator node checks each render node's stage
// identity.
//
// One thread, the coordinator node's, receives every render node's messages.
// The run's state thus needs no lock. The thread goes round the connections in
// turn, and takes at most one message from each per round. A render node that
// sends a film's chunks thus keeps no other render node waiting. When no
// connection has anything, the thread rests a moment. The listener accepts on a
// thread of its own, since a handshake over TCP may take seconds. A connection
// the listener opens waits for the next round, which sends it the run.
//
// Liveness (include/umbra/network/protocol/liveness.h). These threads keep
// the render nodes and the coordinator node alive to each other:
//
// - The coordinator node's thread holds a render node lost once it has heard
//   nothing from it for kSilence, joining or accepted. It judges this when
//   the render node's connection has nothing waiting. A joining render node
//   beats while it opens its stage, so a slow stage loses no render node. A
//   joining render node that hangs is lost, and holds the run no longer.
// - A heartbeat thread posts every render node in the run a heartbeat every
//   kHeartbeatInterval, whatever the coordinator node's thread is doing. The
//   coordinator node's thread may spend longer than kSilence joining the last
//   frame's write. Without the heartbeat thread, every render node would
//   then hold the coordinator node lost.
// - Each render node has an outbox from the moment it is admitted, with a
//   thread of its own (src/coordinator/run/member_outbox.h). The coordinator
//   node's thread and the heartbeat thread post to it, and never send
//   themselves. The run, kAccepted and a refusal go through it too. A send
//   that stalls on one render node's connection thus holds up no message to
//   any other, and neither thread waits on it.
// - A watchdog thread looks at every outbox: a joining render node's, an
//   accepted one's, and a refused one's while its refusal goes. It closes the
//   connection of an outbox whose sends have made no progress for kSilence.
//   Closing ends the send, and loses the render node. So only the render node
//   that stopped reading is lost, joining or accepted.

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "member_outbox.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/provenance/stage_identity.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// A render node of the run, from its connection on.
struct Member {
  // The render node's connections. The run uses the first.
  network::transport::Link link;
  // The render node as it joined. Its number and its host are set from the
  // start, as its greetings gave them, and its devices once it is accepted.
  RenderNodeRun figures;
  // Whether the render node has been accepted yet, and whether it is gone
  // since. A gone render node was lost, or left.
  enum class State : std::uint8_t { kJoining, kAccepted, kGone };
  State state = State::kJoining;
  // The number of devices that fit the current frame, once the render node
  // has committed the frame.
  std::optional<std::uint32_t> fit;
  // What the render node's films cost the coordinator node, and the T chosen
  // for the render node from that cost. The render node's next block
  // carries T (include/umbra/coordinator/run/film_interval.h).
  FilmCosts film_costs;
  FilmInterval film_interval;
  // When the render node was last heard from. It is first when the render
  // node was sent the run, from which it beats.
  std::chrono::steady_clock::time_point heard;
  // What the coordinator node sends the render node, from its admission on.
  // It is made once, before the watchdog thread sees the render node, and
  // stays. It is declared after `link`, so it stops before the connection
  // goes.
  std::optional<MemberOutbox> outbox;

  // The render node's outbox, which it has once it is admitted.
  [[nodiscard]] MemberOutbox& Outbox();
  // How the coordinator node's log lines name the render node: "render node 2
  // (render-02)". One whose hello named no host: "render node 2 (joining)".
  [[nodiscard]] std::string Name() const;

  // Whether the render node renders: it is accepted, and not gone.
  [[nodiscard]] bool IsLive() const { return state == State::kAccepted; }
};

// What happened among the render nodes, as Members::Next gives it.
struct MemberEvent {
  // The kind of event.
  enum class Kind : std::uint8_t {
    // Nothing for the run. There was no message, or Members dealt with it.
    kNone,
    // `member` has just been accepted.
    kJoined,
    // `member`, accepted, sent `received`.
    kMessage,
    // `member`, accepted, is lost. Its connection closed or failed, or it
    // was silent too long.
    kLost,
  };
  Kind kind = Kind::kNone;
  // The render node, or null for kNone.
  Member* UMBRA_NULLABLE member = nullptr;
  // The message, for kMessage. Its payload stays valid until the next call
  // to Next.
  network::transport::Received received;
  // Why the render node is lost, for kLost.
  std::string reason;
};

// The render nodes of a run, as the file's description says. Members is not
// thread-safe. Only its own threads run alongside its caller: the listener,
// heartbeat and watchdog threads, and each outbox's.
class Members {
 public:
  // The render nodes that connect to `listener`. `clock` times their
  // liveness. `listener` and `clock` outlive Members. It starts accepting at
  // once, before the run is known. It greets each connection, which waits
  // for its run until Begin.
  Members(network::transport::Listener& listener UMBRA_LIFETIME_CAPTURE_BY_THIS,
          const network::protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS);
  Members(const Members&) = delete;
  Members& operator=(const Members&) = delete;
  Members(Members&&) = delete;
  Members& operator=(Members&&) = delete;
  // Stops accepting, and closes every connection.
  ~Members();

  // Sets the frame in progress. The run sent to each render node that
  // connects from now on names this frame.
  void SetCurrentFrame(base::quantity::FrameIndex frame) {
    run_.current_frame = frame;
  }

  // Sets the run, once it is known. Each render node, those that connected
  // before included, is sent `run`, with its current frame as
  // SetCurrentFrame updates it. A render node is accepted when its stage
  // identity is `identity`. Call Begin once, before the first Next.
  void Begin(network::protocol::RunMessage run,
             contract::provenance::StageIdentity identity) {
    UMBRA_ASSERT(begun_ == Begun::kNo,
                 "the coordinator node knows its run once, as it starts it");
    run_ = std::move(run);
    identity_ = std::move(identity);
    begun_ = Begun::kYes;
  }

  // Gives the next event of the run:
  //
  // 1. Send the run to each render node that has connected since the last
  //    call.
  // 2. Look at the next connection in turn that has a message, and give
  //    what it means for the run.
  //    a. Deal with a joining render node's join, heartbeat or leave
  //       here. Give kJoined when the render node is accepted.
  //    b. Give an accepted render node silent for kSilence as lost. Forget
  //       a joining one silent for kSilence.
  // 3. Wait a moment when no connection has anything.
  //
  // Fails with the listener's error when the listener fails.
  [[nodiscard]] std::expected<MemberEvent, base::core::Error> Next();

  // Sends a copy of `message` to `member` through its outbox,
  // and returns at once. A send that fails, or that the watchdog ends,
  // closes the connection. The next look at the connection gives the render
  // node as lost.
  template <typename Message>
  void Send(Member& member, const Message& message) {
    Post(member, [message](network::transport::Connection& connection) {
      return network::protocol::Send(connection, message);
    });
  }
  // Sends a message of `kind`, with no payload, to `member`, as Send does.
  static void SendEmpty(Member& member, network::transport::MessageKind kind);

  // Removes `member`, accepted, which is gone from the run: lost or left.
  // Its connection closes. Nothing more is read from it, and no heartbeat
  // is sent to it. It stays in accepted().
  void Remove(Member& member) UMBRA_EXCLUDES(in_run_mutex_);

  // The accepted render node of number `number`, or null when there is
  // none.
  [[nodiscard]] Member* UMBRA_NULLABLE
  Find(base::identity::RenderNodeId number) const;

  // The render nodes accepted, in the order they joined, those gone since
  // included.
  [[nodiscard]] const std::vector<Member*>& accepted() const
      UMBRA_LIFETIMEBOUND {
    return accepted_;
  }

  // Whether a render node accepted is still in the run.
  [[nodiscard]] bool HasLive() const;

  // Whether a render node is on its way into the run. Either its connection
  // is open, it was sent the run, and it is not accepted yet. Or the
  // listener accepted its connection, and it is not admitted yet.
  [[nodiscard]] bool HasJoining() UMBRA_EXCLUDES(mutex_);

  // Whether a render node was lost before it joined: its connection closed,
  // or it was silent for kSilence. Such a render node can join no more. A
  // render node turned away, or refused, is not lost.
  [[nodiscard]] bool HasLostJoining() const {
    return lost_joining_ == LostJoining::kYes;
  }

  // The render nodes refused, or unable to open the stage.
  [[nodiscard]] const std::vector<TurnedAway>& turned_away() const
      UMBRA_LIFETIMEBOUND {
    return turned_away_;
  }

  // Ends the run, and says so to each render node in it (kEnd). Returns
  // once each kEnd has gone, or failed. Each connection stays open for the
  // render node's last figures, until Close.
  void End();

  // Closes every connection, which cuts the run short.
  void Close() UMBRA_EXCLUDES(in_run_mutex_);

 private:
  // Gives the render node of `link` its outbox, and posts it the run. The
  // render node then joins.
  void Admit(network::transport::Link link) UMBRA_EXCLUDES(in_run_mutex_);
  // Handles the connection of the render node at `position` of members_,
  // which closed or failed. Gives kLost for an accepted render node, and
  // forgets a joining one.
  [[nodiscard]] MemberEvent Lost(std::size_t position);
  // Handles the render node at `position` of members_, silent for kSilence.
  // Gives kLost for an accepted render node, and forgets a joining one.
  [[nodiscard]] MemberEvent Silent(std::size_t position);
  // Forgets the joining render node at `position` of members_, lost for
  // `why`. Warns of it, closes its connection, and takes its sampled waits
  // off the process's board.
  void ForgetJoining(std::size_t position, std::string_view why)
      UMBRA_EXCLUDES(in_run_mutex_);
  // Handles `received`, which the render node at `position` of members_ sent.
  // Gives the message for an accepted render node. Deals with it, as
  // Joining does, for a joining one.
  [[nodiscard]] MemberEvent Received(
      std::size_t position, const network::transport::Received& received);
  // Handles `received`, which the joining render node at `position` of
  // members_ sent. Accepts or refuses its join. Hears its heartbeat, which
  // changes nothing of the run. Turns it away for a leave or any other
  // message. Gives kJoined when it accepts the render node.
  [[nodiscard]] MemberEvent Joining(
      std::size_t position, const network::transport::Received& received);
  // Hears `heartbeat`, which the joining render node at `position` of
  // members_ sent while it opens its stage. Puts its sampled waits on the
  // process's board. Turns the render node away when the heartbeat does not
  // read.
  [[nodiscard]] MemberEvent HearJoining(
      std::size_t position, const network::transport::Received& heartbeat);
  // Accepts the joining render node at `position`, which sent `ready`. Refuses
  // it when its stage identity is not the coordinator node's.
  [[nodiscard]] MemberEvent Join(std::size_t position,
                                 network::protocol::NodeReady ready)
      UMBRA_EXCLUDES(in_run_mutex_);
  // Refuses the joining render node at `position`, which joined, for `reason`.
  // Warns of it, and turns it away. Posts it the refusal (kRefused), and
  // keeps it in leaving_ while the refusal goes.
  void Refuse(std::size_t position, std::string reason)
      UMBRA_EXCLUDES(in_run_mutex_);
  // Turns the joining render node at `position` away for `reason`, which was
  // already warned of. Keeps it in turned_away_, closes its connection and
  // forgets it.
  void TurnAway(std::size_t position, std::string reason)
      UMBRA_EXCLUDES(in_run_mutex_);
  // Takes the joining render node at `position` out of members_ and
  // watched_, and keeps it in turned_away_ for `reason`. Gives the render
  // node, whose connection is still open.
  [[nodiscard]] std::unique_ptr<Member> Release(std::size_t position,
                                                std::string reason)
      UMBRA_EXCLUDES(in_run_mutex_);
  // Closes and forgets each refused render node of leaving_ whose refusal
  // has gone, or failed.
  void ReapLeaving() UMBRA_EXCLUDES(in_run_mutex_);
  // Takes `member` out of watched_. The watchdog then looks at its outbox no
  // more, and the render node may go.
  void Unwatch(const Member& member) UMBRA_EXCLUDES(in_run_mutex_);
  // Accepts the connections the listener opens, until stopped.
  void Accept(const std::stop_token& stop);
  // Posts a heartbeat to each render node in the run every
  // kHeartbeatInterval of the clock, until stopped.
  void Beat(const std::stop_token& stop) UMBRA_EXCLUDES(in_run_mutex_);
  // Posts `message` to the outbox of `member`, which is admitted.
  static void Post(Member& member, MemberOutbox::Message message);
  // A copy of in_run_, for the heartbeat and watchdog threads.
  [[nodiscard]] std::vector<Member*> InRun() UMBRA_EXCLUDES(in_run_mutex_);
  // Looks at the connection of the render node at `position` of members_.
  // Gives what it means for the run when the connection has a message, is
  // closed, or is of a render node silent too long. Gives nothing when the
  // connection has nothing.
  [[nodiscard]] std::optional<MemberEvent> Look(std::size_t position);
  // Watches the outbox of each render node of watched_, until stopped
  // (MemberOutbox::Watch).
  void Watch(const std::stop_token& stop) UMBRA_EXCLUDES(in_run_mutex_);

  network::transport::Listener* listener_;
  // Whether Begin has been called.
  enum class Begun : std::uint8_t { kNo, kYes };
  // Whether Begin has given the run, which Next sends to each render node.
  // Without the run, a render node would be sent an empty run.
  Begun begun_ = Begun::kNo;
  network::protocol::RunMessage run_;
  contract::provenance::StageIdentity identity_;
  const network::protocol::Clock* clock_;
  // Every render node with an open connection, joining or accepted, in the
  // order they connected.
  std::vector<std::unique_ptr<Member>> members_;
  // See accepted().
  std::vector<Member*> accepted_;
  // The position in members_ of the connection to look at first next time.
  std::size_t next_ = 0;
  // See turned_away().
  std::vector<TurnedAway> turned_away_;
  // The render nodes refused whose refusal has not gone yet. Each leaves
  // once its outbox has sent the refusal, or failed to.
  std::vector<std::unique_ptr<Member>> leaving_;
  // Whether a render node was lost before it joined. See HasLostJoining().
  enum class LostJoining : std::uint8_t { kNo, kYes };
  LostJoining lost_joining_ = LostJoining::kNo;
  // Guards what the listener's thread hands over.
  std::mutex mutex_;
  // The connections opened that have not been sent the run yet.
  std::deque<network::transport::Link> connected_ UMBRA_GUARDED_BY(mutex_);
  // The listener's error, once it fails.
  std::optional<base::core::Error> failed_ UMBRA_GUARDED_BY(mutex_);
  // Guards in_run_ and watched_.
  std::mutex in_run_mutex_;
  // The render nodes the heartbeat and watchdog threads look after:
  // accepted, and neither removed nor closed since. An accepted Member, and
  // its outbox, live as long as Members. The heartbeat thread may thus post
  // to a Member it copied from here, after the coordinator node's thread
  // removed it. The send then fails on its closed connection.
  std::vector<Member*> in_run_ UMBRA_GUARDED_BY(in_run_mutex_);
  // The render nodes whose outbox the watchdog looks at: joining, accepted
  // and in the run, or leaving. A joining or leaving Member goes once it is
  // taken out of here. So the watchdog looks at it under the lock, never at
  // a copy.
  std::vector<Member*> watched_ UMBRA_GUARDED_BY(in_run_mutex_);
  // The threads that accept, watch the sends, and beat. They are declared
  // last, so they stop before what they use is destroyed.
  std::jthread accepting_;
  std::jthread watching_;
  std::jthread beating_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
