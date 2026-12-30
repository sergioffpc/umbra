// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The members of a run: the render nodes, as the coordinator node holds them,
// from their connection until they are gone.
// include/umbra/coordinator/run/coordinator_node.h says how a render node joins
// a run, and when it is lost. This file says which threads look after the
// render nodes, and why.
//
// The problem. The coordinator node talks with many render nodes at once. Each
// may fail, hang or stop reading at any moment. None of that may hold up the
// others, or make them believe that the coordinator node is gone.
//
// The listener may fail too. The accept thread then warns of it once and
// ends, and the run goes on with the render nodes it has
// (include/umbra/coordinator/run/coordinator_node.h, under Losses).
//
// One thread receives. The coordinator node's thread takes the messages of all
// the render nodes, and changes the state of the run. No other thread touches
// that state, so it needs no lock. The thread goes round the connections:
//
//           ┌─▶ render node 1 ─▶ render node 2 ─▶ render node 3 ─┐
//           └────────────────────────────────────────────────────┘
//
// It takes one message at a time, and goes on with the next connection. So a
// render node that sends a large film, piece after piece, keeps nobody waiting
// for more than one piece. When no connection has a message, the thread rests 1
// ms.
//
// The other threads do what must not wait for that one:
//
//   thread            what it does             why not the thread above
//   accept            greets each render node  a greeting may take seconds
//                     that connects
//   heartbeat         posts a heartbeat every  the render nodes must hear
//                     second to each render    one even while the thread
//                     node that has the run    waits for a write to end
//   outbox, one per   sends what is posted     a send waits when the other
//   render node       for the render node      end does not read
//   send watch        closes a connection on   the outbox itself is stuck
//                     which no send moves      in the send
//
// include/umbra/network/service/outbox.h says more of the outbox and of the
// send watch.
// include/umbra/network/protocol/liveness.h says what a heartbeat and silence
// are.
//
// Silence. The coordinator node's thread holds a render node lost once it has
// heard nothing from it for more than 5 s (kSilence). It judges that only when
// no message of the render node is waiting to be read. A render node sends
// heartbeats from the moment that it has the run, also while it opens its
// stage. So a stage that takes minutes to open loses nobody. The other way
// round, the heartbeat thread starts with a render node as soon as the run is
// posted to it. So a render node that is not accepted yet notices a coordinator
// node that hangs.
//
// Slow stages. The coordinator node warns of a render node that is slow to open
// its stage, and goes on waiting for it. The render node may be hanging, for
// example on a file that never answers. But its heartbeats come from a thread
// of their own, and go on, so it is never silent. The coordinator node cannot
// tell it from a render node whose stage is only large. So it loses nobody for
// this. The first line comes once the render node has been joining for 30 s.
// The next ones come each time that the time joining has doubled, so that a
// stage that takes an hour does not fill the log:
//
//   the run
//   0    30 s  1 min       2 min                   4 min
//   ├─────┼─────┼───────────┼───────────────────────┼───▶ time joining
//        line  line        line                    line
//
// The signal SIGUSR1, sent to the render node, shows where it hangs
// (apps/umbra/thread_stacks.h).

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

#include "hang_watch.h"
#include "umbra/base/core/error.h"
#include "umbra/base/core/safety.h"
#include "umbra/base/diagnostic/progress.h"
#include "umbra/base/identity/identity.h"
#include "umbra/base/quantity/numbered.h"
#include "umbra/contract/stage_identity/stage_identity.h"
#include "umbra/coordinator/run/coordinator_node.h"
#include "umbra/coordinator/run/film_interval.h"
#include "umbra/network/protocol/learning_messages.h"  // IWYU pragma: keep, for Send.
#include "umbra/network/protocol/liveness.h"
#include "umbra/network/protocol/protocol.h"
#include "umbra/network/service/outbox.h"
#include "umbra/network/transport/connection.h"
#include "umbra/network/transport/message.h"
#include "umbra/network/transport/transport.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator::run {

// How long a render node may be joining before the coordinator node first warns
// that it is still opening its stage.
inline constexpr std::chrono::seconds kSlowStage{30};

// How long a joining render node's devices compile their programs before the
// coordinator node shows the compile, as a line of its own. Programs that a
// cache holds are ready in less, so that line shows only a true compile,
// which takes seconds.
inline constexpr std::chrono::seconds kCompileShown{1};

// A render node of the run, from its connection on.
struct Member {
  // A render node that the coordinator node admits now. Its silence counts
  // from now on, by `clock`, which outlives it.
  explicit Member(
      const network::protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS)
      : silence(clock) {}

  // The render node's connections. The run uses the first, `control`.
  network::transport::Link link;
  // The render node as it joined. Its number and its host are set from the
  // start, as its greetings gave them, and its devices once it is accepted.
  RenderNodeRun figures;
  // Where the render node is in the run:
  // - joining: it was sent the run, and opens the stage;
  // - accepted: it renders;
  // - gone: it was accepted, and was lost or left since.
  enum class State : std::uint8_t { kJoining, kAccepted, kGone };
  State state = State::kJoining;
  // How the render node came to the run, as its kReady said: the coordinator
  // node's own render node is the one that `umbra render` forked.
  network::protocol::NodeOrigin origin = network::protocol::NodeOrigin::kJoined;
  // The number of devices that fit the current frame, once the render node
  // has committed the frame.
  std::optional<std::uint32_t> fit;
  // What the films of the render node cost the coordinator node, and the T that
  // was chosen from it. The next zone of the render node carries T
  // (include/umbra/coordinator/run/film_interval.h).
  FilmCosts film_costs;
  FilmInterval film_interval;
  // How long the render node has sent nothing
  // (include/umbra/network/protocol/liveness.h). The time counts from the
  // moment when the coordinator node admits the render node, and posts it the
  // run.
  network::protocol::SilenceWatch silence;
  // When the coordinator node posted the render node the run. The render node
  // is joining from then on.
  std::chrono::steady_clock::time_point joining_since;
  // How long the render node is joining when the next warning of its slow stage
  // is due: kSlowStage, doubled until it is later than the last warning.
  std::chrono::seconds slow_after = kSlowStage;
  // Times the wait for the films of the render node, from the moment that the
  // coordinator node asks it to stop.
  HangWatch leaving;
  // The line of the compile of the render node's programs, from the heartbeat
  // that says it has lasted kCompileShown to its kReady, which ends it. Null at
  // any other time.
  std::unique_ptr<base::diagnostic::ProgressPhase> compiling;
  // What sends to the render node. It is there from the moment that the render
  // node is admitted. It is declared after `link`, so it stops before the
  // connection is destroyed.
  std::optional<network::service::Outbox> outbox;

  // The render node's outbox, which it has once it is admitted.
  [[nodiscard]] network::service::Outbox& Outbox();
  // How the coordinator node's log lines name the render node: "render node 2
  // (render-02)". One whose hello named no host: "render node 2 (joining)".
  [[nodiscard]] std::string Name() const;

  // Whether the render node renders: it is accepted, and not gone.
  [[nodiscard]] bool IsLive() const { return state == State::kAccepted; }
  // Whether the render node has committed the current frame with a device
  // that fits it. Until its commit comes, and when every device sits the
  // frame out, it renders no pass of the frame.
  [[nodiscard]] bool HasFitDevice() const { return fit.value_or(0U) > 0U; }
};

// Logs that `member`, accepted, leaves the run as `bye` says. Warns when it
// leaves for a problem, and logs at info when it was asked to leave. Gives why
// it leaves: the reason, then the error if there is one.
std::string LogLeave(const Member& member,
                     const network::protocol::NodeBye& bye);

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
// thread-safe: only the coordinator node's thread calls it. The other threads
// of the description are its own.
class Members {
 public:
  // The render nodes that connect to `listener`. It accepts and greets them
  // from now on, although the run is not known yet. They wait for the run until
  // Begin. `clock` times the heartbeats, the silence and the slow stages.
  // `listener` and `clock` outlive Members.
  Members(network::transport::Listener& listener UMBRA_LIFETIME_CAPTURE_BY_THIS,
          const network::protocol::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS);
  Members(const Members&) = delete;
  Members& operator=(const Members&) = delete;
  Members(Members&&) = delete;
  Members& operator=(Members&&) = delete;
  // Stops accepting, and closes every connection.
  ~Members();

  // Gives the run, once it is known. Every render node is then sent `run`,
  // those that connected before included. A render node is accepted when its
  // stage identity equals `identity`. Call Begin once, before the first Next.
  void Begin(network::protocol::RunMessage run,
             contract::stage_identity::StageIdentity identity) {
    UMBRA_ASSERT(begun_ == Begun::kNo,
                 "the coordinator node knows its run once, as it starts it");
    run_ = std::move(run);
    identity_ = std::move(identity);
    begun_ = Begun::kYes;
  }

  // Takes one round over the render nodes, and gives what it means for the run:
  // 1. Sends the run to each render node that has connected since the last
  //    round.
  // 2. Looks at each connection in turn, from the one after the last that gave
  //    an event, until one gives an event:
  //    a. A message of an accepted render node is for the run (kMessage).
  //    b. A message of a joining render node is dealt with here. The event is
  //       kJoined when the render node is accepted, and kNone otherwise.
  //    c. An accepted render node whose connection closed, or that was silent
  //       for more than kSilence, is lost (kLost). A joining one is forgotten.
  //    d. A joining render node that is slow to open its stage gives no event.
  //       Next warns of it when a line is due.
  // 3. When no connection gives an event, rests 1 ms.
  [[nodiscard]] MemberEvent Next();

  // Posts a copy of `message` to the outbox of `member`, and returns at once.
  // When the send fails later, or does not move, the connection closes. The
  // next look at it then gives the render node as lost.
  template <typename Message>
  void Send(Member& member, const Message& message) {
    Post(member, [message](network::transport::Connection& connection) {
      return network::protocol::Send(connection, message);
    });
  }
  // Sends a message of `kind`, with no payload, to `member`, as Send does.
  static void SendEmpty(Member& member, network::transport::MessageKind kind);

  // Takes `member`, accepted, out of the run, since it is lost or has left. Its
  // connection closes. It stays in accepted().
  void Remove(Member& member) UMBRA_EXCLUDES(reached_mutex_);

  // Takes `member`, lost between two frames because of `why`, out of the run,
  // as Remove does. Logs it, and HasLostIdle holds from now on.
  void Lose(Member& member, std::string_view why)
      UMBRA_EXCLUDES(reached_mutex_);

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

  // Whether a render node is on its way into the run: it has connected, and is
  // not accepted, refused or lost yet.
  [[nodiscard]] bool HasJoining() UMBRA_EXCLUDES(mutex_);

  // The listener's error, once the listener has failed, and none while it
  // accepts. After a failure, no render node connects any more. Those that
  // connected before it still join the run (HasJoining).
  [[nodiscard]] std::optional<base::core::Error> ListenerFailure()
      UMBRA_EXCLUDES(mutex_);

  // The coordinator node's own render node, the one that `umbra render`
  // forked, once it is accepted: live, or gone since. Null before.
  [[nodiscard]] const Member* UMBRA_NULLABLE Own() const;

  // Whether a render node was lost while no frame was in progress for it:
  // before it joined, or between two frames (Lose). A render node that was
  // refused, or that said why it leaves, does not count.
  [[nodiscard]] bool HasLostIdle() const {
    return lost_idle_ == LostIdle::kYes;
  }

  // The render nodes refused, or unable to open the stage.
  [[nodiscard]] const std::vector<TurnedAway>& turned_away() const
      UMBRA_LIFETIMEBOUND {
    return turned_away_;
  }

  // Tells each of the Listeners that the run ends (kEnd). Returns once each
  // kEnd has gone, or failed. The connections stay open until Close, for the
  // figures of the last frame.
  void End();

  // Closes every connection.
  void Close() UMBRA_EXCLUDES(reached_mutex_);

 private:
  // The render nodes that hear of the run's end: each one in the run, and each
  // that is joining it and has read what it was sent. A joining render node
  // that reads nothing would hold the end up, and no frame depends on it.
  [[nodiscard]] std::vector<Member*> Listeners();
  // Takes up the render node of `link`: gives it its outbox, and posts it the
  // run. It is joining from then on.
  void Admit(network::transport::Link link) UMBRA_EXCLUDES(reached_mutex_);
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
      UMBRA_EXCLUDES(reached_mutex_);
  // Handles `received`, which the render node at `position` of members_ sent.
  // Gives the message for an accepted render node. Deals with it, as
  // Joining does, for a joining one.
  [[nodiscard]] MemberEvent Received(
      std::size_t position, const network::transport::Received& received);
  // Forgets the joining render node at `position` of members_. Closes its
  // connection, and takes its sampled waits off the process's board.
  void Forget(std::size_t position) UMBRA_EXCLUDES(reached_mutex_);
  // Handles `received`, which the joining render node at `position` of members_
  // sent. A kReady is accepted or refused. A heartbeat only says that the
  // render node is alive. A leave is dealt with as LeaveJoining does. Anything
  // else turns the render node away. Gives kJoined when the render node is
  // accepted.
  [[nodiscard]] MemberEvent Joining(
      std::size_t position, const network::transport::Received& received);
  // Handles `bye`, the leave of the joining render node at `position` of
  // members_. One that was asked to leave is forgotten, and logged at info. So
  // is one whose devices are not of the run's kind. One
  // that has a problem is turned away with a warning, and so is one whose leave
  // does not decode.
  void LeaveJoining(std::size_t position,
                    const network::transport::Received& bye)
      UMBRA_EXCLUDES(reached_mutex_);
  // Handles `heartbeat`, which the joining render node at `position` of
  // members_ sent while it opens its stage. Puts the time that it waited on
  // files on the process's board, for the IO line of the progress
  // (include/umbra/base/machine/live_waits.h). Turns the render node away when
  // the heartbeat does not decode.
  [[nodiscard]] MemberEvent HearJoining(
      std::size_t position, const network::transport::Received& heartbeat);
  // Accepts the joining render node at `position`, which sent `ready`. Refuses
  // it when its stage identity is not the coordinator node's.
  [[nodiscard]] MemberEvent Join(std::size_t position,
                                 network::protocol::NodeReady ready)
      UMBRA_EXCLUDES(reached_mutex_);
  // Refuses the joining render node at `position`, which joined, for `reason`.
  // Warns of it, and turns it away. Posts it the refusal (kRefused), and
  // keeps it in leaving_ while the refusal goes.
  void Refuse(std::size_t position, std::string reason)
      UMBRA_EXCLUDES(reached_mutex_);
  // Turns the joining render node at `position` away for `reason`, which was
  // already warned of. Keeps it in turned_away_, closes its connection and
  // forgets it.
  void TurnAway(std::size_t position, std::string reason)
      UMBRA_EXCLUDES(reached_mutex_);
  // Takes the joining render node at `position` out of members_ and
  // reached_, and keeps it in turned_away_ for `reason`. Gives the render
  // node, whose connection is still open.
  [[nodiscard]] std::unique_ptr<Member> Release(std::size_t position,
                                                std::string reason)
      UMBRA_EXCLUDES(reached_mutex_);
  // Closes and forgets each refused render node of leaving_ whose refusal
  // has gone, or failed.
  void ReapLeaving() UMBRA_EXCLUDES(reached_mutex_);
  // Takes `member` out of reached_. The other threads then touch its outbox no
  // more, and the render node may go.
  void Unreach(const Member& member) UMBRA_EXCLUDES(reached_mutex_);
  // Accepts the connections the listener opens, until stopped.
  void Accept(const std::stop_token& stop);
  // Posts a heartbeat to each render node of reached_ every
  // kHeartbeatInterval of the clock, until stopped.
  void Beat(const std::stop_token& stop) UMBRA_EXCLUDES(reached_mutex_);
  // Posts one heartbeat to each render node of reached_.
  void PostHeartbeats() UMBRA_EXCLUDES(reached_mutex_);
  // Posts `message` to the outbox of `member`, which is admitted.
  static void Post(Member& member, network::service::Outbox::Message message);
  // Looks at the connection of the render node at `position` of members_.
  // Gives what it means for the run when the connection has a message, is
  // closed, or is of a render node silent too long. Gives nothing when the
  // connection has nothing, and warns then of a stage that is slow to open.
  [[nodiscard]] std::optional<MemberEvent> Look(std::size_t position);
  // Watches the outbox of each render node of reached_, until stopped
  // (network::service::Outbox::Watch).
  void Watch(const std::stop_token& stop) UMBRA_EXCLUDES(reached_mutex_);

  network::transport::Listener* listener_;
  // Whether Begin has been called.
  enum class Begun : std::uint8_t { kNo, kYes };
  // Whether Begin has given the run, which Next sends to each render node.
  // Without the run, a render node would be sent an empty run.
  Begun begun_ = Begun::kNo;
  network::protocol::RunMessage run_;
  contract::stage_identity::StageIdentity identity_;
  const network::protocol::Clock* clock_;
  // Every render node admitted, in the order in which they connected. Those
  // refused, turned away or lost before they joined are taken out. Those gone
  // since they were accepted stay, since others hold pointers to them.
  std::vector<std::unique_ptr<Member>> members_;
  // See accepted().
  std::vector<Member*> accepted_;
  // The position in members_ of the connection to look at first next time.
  std::size_t next_ = 0;
  // See turned_away().
  std::vector<TurnedAway> turned_away_;
  // The render nodes refused, whose refusal may not have gone yet. Each is
  // destroyed once its outbox has sent the refusal, or failed to.
  std::vector<std::unique_ptr<Member>> leaving_;
  // See HasLostIdle().
  enum class LostIdle : std::uint8_t { kNo, kYes };
  LostIdle lost_idle_ = LostIdle::kNo;
  // Guards what the listener's thread hands over.
  std::mutex mutex_;
  // The connections opened that have not been sent the run yet.
  std::deque<network::transport::Link> connected_ UMBRA_GUARDED_BY(mutex_);
  // The listener's error, once it fails.
  std::optional<base::core::Error> listener_failure_ UMBRA_GUARDED_BY(mutex_);
  // Guards reached_. The heartbeat thread posts to the outboxes under it,
  // and the send watch looks at them. So it comes before an outbox's lock
  // (include/umbra/network/service/outbox.h).
  std::mutex reached_mutex_;
  // The render nodes that something is sent to: joining, accepted, or refused
  // and leaving. The run is the first thing posted to each. The heartbeat
  // thread posts to their outboxes, and the send watch looks at them. A joining
  // or a leaving Member is destroyed once it is out of here. So both threads
  // use them under the lock, and never a copy.
  std::vector<Member*> reached_ UMBRA_GUARDED_BY(reached_mutex_);
  // The threads that accept, watch the sends, and send heartbeats. They are
  // declared last, so they stop before what they use is destroyed.
  std::jthread accepting_;
  std::jthread watching_;
  std::jthread beating_;
};

}  // namespace umbra::coordinator::run

UMBRA_ASSUME_NONNULL_END
