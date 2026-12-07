// SPDX-License-Identifier: Apache-2.0
// Copyright The Umbra Authors
//
// The render nodes of a run, as the coordinator holds them: those joining,
// which have been sent the run and are opening the stage, and those
// accepted, which render. What joining is, and why the coordinator checks
// each render node's identity, is in include/umbra/coordinator/coordinator.h.
//
// One thread, the coordinator's, receives every render node's messages, so
// that the run's state needs no lock: it goes round the connections in turn,
// taking at most one message of each per round, so that a render node
// sending a film's chunks keeps no other waiting, and rests a moment when
// none has anything. The listener accepts on a thread of its own, since a
// handshake over TCP may take seconds; a connection it opens waits for the
// next round, which sends it the run.
//
// Liveness (include/umbra/remote/liveness.h). The same thread sends every
// render node accepted a heartbeat every kHeartbeatInterval, and holds one
// lost once it has heard nothing from it for kSilence, judged when its
// connection has nothing waiting. Every message to a render node goes out
// on that thread too, so at most one send is under way at a time: a
// watchdog thread looks at it, and closes the connection of one that has
// made no progress for kSilence, which ends the send, and loses the render
// node, so that a render node that stopped reading holds up no other.

#ifndef UMBRA_COORDINATOR_MEMBERS_H_
#define UMBRA_COORDINATOR_MEMBERS_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/message.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/coordinator/film_interval.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
#include "umbra/remote/liveness.h"
#include "umbra/remote/protocol.h"
#include "umbra/render/stage_identity.h"

UMBRA_ASSUME_NONNULL_BEGIN

namespace umbra::coordinator {

// A render node of the run, from its connection on.
struct Member {
  // Its connections; the first is the one the run uses.
  cluster::Link link;
  // As it joined: its number from the start, its host and devices once
  // accepted.
  RenderNodeRun figures;
  // Whether it has been accepted yet, and whether it is gone since: lost,
  // or left.
  enum class State : std::uint8_t { kJoining, kAccepted, kGone };
  State state = State::kJoining;
  // The devices that fit the current frame, once it has committed it.
  std::optional<std::uint32_t> fit;
  // What its films cost the coordinator, and the T chosen for it from
  // them, which its next block carries
  // (include/umbra/coordinator/film_interval.h).
  FilmCosts film_costs;
  FilmInterval film_interval;
  // When it was last heard from, once accepted.
  std::chrono::steady_clock::time_point heard;
  // Why its connection was closed under it, once it was: a send to it that
  // failed, or made no progress.
  std::string closed;

  // How the coordinator's lines name it: "render node 2 (render-02)", or
  // "render node 2 (joining)" before it says its host.
  [[nodiscard]] std::string Name() const;

  // Whether it renders: accepted, and not gone.
  [[nodiscard]] bool IsLive() const { return state == State::kAccepted; }
};

// What happened among the render nodes, as Members::Next gives it.
struct MemberEvent {
  // What it is.
  enum class Kind : std::uint8_t {
    // Nothing for the run: no message, or one Members dealt with itself.
    kNone,
    // `member` has just been accepted.
    kJoined,
    // `member`, accepted, sent `received`.
    kMessage,
    // `member`, accepted, is lost: its connection closed or failed, or it
    // was silent too long.
    kLost,
  };
  Kind kind = Kind::kNone;
  // The render node; null for kNone.
  Member* UMBRA_NULLABLE member = nullptr;
  // The message, for kMessage: its payload valid until the next Next.
  cluster::Received received;
  // Why it is lost, for kLost.
  std::string reason;
};

// The render nodes of a run, as above. Not thread-safe but for its
// listener's thread, which is its own.
class Members {
 public:
  // The render nodes that connect to `listener`, their liveness timed by
  // `clock`; `listener` and `clock` outlive it. Starts accepting at once,
  // before the run is known: each connection is greeted, and waits for its
  // run, until Begin.
  Members(cluster::Listener& listener UMBRA_LIFETIME_CAPTURE_BY_THIS,
          const remote::Clock& clock UMBRA_LIFETIME_CAPTURE_BY_THIS);
  Members(const Members&) = delete;
  Members& operator=(const Members&) = delete;
  Members(Members&&) = delete;
  Members& operator=(Members&&) = delete;
  // Stops accepting, and closes every connection.
  ~Members();

  // The frame in progress, which the run sent to a render node that
  // connects from now on names.
  void SetCurrentFrame(std::uint32_t frame) { run_.current_frame = frame; }

  // The run is known: each render node, those that connected before
  // included, is sent `run`, its current frame updated by SetCurrentFrame,
  // and accepted when its stage's identity is `identity`. Call it once,
  // before the first Next.
  void Begin(remote::RunMessage run, render::StageIdentity identity) {
    run_ = std::move(run);
    identity_ = std::move(identity);
  }

  // Sends the run to each render node that has connected since, and a
  // heartbeat to each accepted when one is due, then looks at the next
  // connection in turn that has a message, and gives what it means for the
  // run; a joining render node's join, or leave, it deals with itself, and
  // gives kJoined when it accepts it; an accepted one silent for kSilence
  // it gives as lost. Waits a moment when no connection has anything.
  // Fails with the listener's error when it fails.
  [[nodiscard]] std::expected<MemberEvent, core::Error> Next();

  // Sends `message` to `member`, under the watchdog's eye; a send that
  // fails closes the connection, which the next look at it gives as lost.
  template <typename Message>
  void Send(Member& member, const Message& message) {
    Sent(member, [&](cluster::Connection& connection) {
      return remote::Send(connection, message);
    });
  }
  // Sends a message of `kind`, with no payload, to `member`, as Send does.
  void SendEmpty(Member& member, cluster::MessageKind kind);

  // `member`, accepted, is gone from the run: lost or left. Its connection
  // closes, and nothing more is read from it; it stays in accepted().
  static void Remove(Member& member);

  // The render node of number `number`, accepted; null when there is none.
  [[nodiscard]] Member* UMBRA_NULLABLE Find(std::uint32_t number) const;

  // The render nodes accepted, in the order they joined, those gone since
  // included.
  [[nodiscard]] const std::vector<Member*>& accepted() const
      UMBRA_LIFETIMEBOUND {
    return accepted_;
  }

  // Whether a render node accepted is still in the run.
  [[nodiscard]] bool HasLive() const;

  // Whether a render node is on its way into the run: its connection open,
  // sent the run, and not accepted yet, or accepted by the listener and
  // not admitted yet.
  [[nodiscard]] bool HasJoining() UMBRA_EXCLUDES(mutex_);

  // The render nodes refused, or unable to open the stage.
  [[nodiscard]] const std::vector<TurnedAway>& turned_away() const
      UMBRA_LIFETIMEBOUND {
    return turned_away_;
  }

  // Ends the run: says so to each render node in it (kEnd); its
  // connection stays open for its last figures, until Close.
  void End();

  // Closes every connection, the run cut short.
  void Close();

 private:
  // Sends the run to the render node of `link`, which joins then.
  void Admit(cluster::Link link);
  // The connection of the render node at `index` of members_ closed or
  // failed: gives kLost for one accepted, and forgets one joining.
  [[nodiscard]] MemberEvent Lost(std::size_t index);
  // The render node at `index` of members_ sent `received`: gives it for
  // one accepted, and deals with it for one joining, as Joining does.
  [[nodiscard]] MemberEvent Received(std::size_t index,
                                     const cluster::Received& received);
  // The joining render node at `index` of members_ sent `received`: accepts
  // or refuses its join, or turns it away for its leave or anything else;
  // gives kJoined when it accepts it.
  [[nodiscard]] MemberEvent Joining(std::size_t index,
                                    const cluster::Received& received);
  // Accepts the joining render node at `index`, of `join`, or refuses it
  // when its identity is not the coordinator's.
  [[nodiscard]] MemberEvent Join(std::size_t index, remote::NodeJoin join);
  // Refuses the joining render node at `index`, which joined, for `reason`:
  // warns of it, says it to the render node (kRefused), and turns it away.
  void Refuse(std::size_t index, std::string reason);
  // Turns the joining render node at `index` away for `reason`, which was
  // warned of: keeps it in turned_away_, closes its connection and forgets
  // it.
  void TurnAway(std::size_t index, std::string reason);
  // Accepts the connections the listener opens, until stopped.
  void Accept(const std::stop_token& stop);
  // Sends a heartbeat to each render node in the run, when one is due.
  void Beat();
  // Has `send` send a message on `member`'s connection, watched, as Send
  // says.
  void Sent(Member& member,
            const std::function<
                std::expected<void, core::Error>(cluster::Connection&)>& send);
  // Looks at the connection of the render node at `index` of members_:
  // what it means for the run when it has a message, is closed, or is of
  // a render node silent too long; none when it has nothing.
  [[nodiscard]] std::optional<MemberEvent> Look(std::size_t index);
  // Watches the send under way, if any, until stopped: closes its
  // connection once it has made no progress for kSilence.
  void Watch(const std::stop_token& stop);

  cluster::Listener* listener_;
  remote::RunMessage run_;
  render::StageIdentity identity_;
  const remote::Clock* clock_;
  // When the next heartbeat is due.
  std::chrono::steady_clock::time_point beat_;
  // Every render node with an open connection, joining or accepted, in the
  // order they connected.
  std::vector<std::unique_ptr<Member>> members_;
  // See accepted().
  std::vector<Member*> accepted_;
  // The index in members_ of the connection to look at first next time.
  std::size_t next_ = 0;
  // See turned_away().
  std::vector<TurnedAway> turned_away_;
  // Guards what the listener's thread hands over.
  std::mutex mutex_;
  // The connections opened that have not been sent the run yet.
  std::deque<cluster::Link> connected_ UMBRA_GUARDED_BY(mutex_);
  // The listener's error, once it fails.
  std::optional<core::Error> failed_ UMBRA_GUARDED_BY(mutex_);
  // Guards the send under way, which the watchdog looks at.
  std::mutex send_mutex_;
  // The connection of the send under way; null between sends.
  cluster::Connection* UMBRA_NULLABLE sending_ UMBRA_GUARDED_BY(send_mutex_) =
      nullptr;
  // Counts the sends, so that the watchdog tells one from the next.
  std::uint64_t sends_ UMBRA_GUARDED_BY(send_mutex_) = 0;
  // Whether the watchdog closed the connection of the send under way.
  enum class Stalled : std::uint8_t { kNo, kYes };
  Stalled stalled_ UMBRA_GUARDED_BY(send_mutex_) = Stalled::kNo;
  // Accepts, and watches the sends; declared last, so that they stop
  // before what they use goes.
  std::jthread accepting_;
  std::jthread watching_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_MEMBERS_H_
