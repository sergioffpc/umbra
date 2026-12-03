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

#ifndef UMBRA_COORDINATOR_MEMBERS_H_
#define UMBRA_COORDINATOR_MEMBERS_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "umbra/cluster/connection.h"
#include "umbra/cluster/transport.h"
#include "umbra/coordinator/coordinator.h"
#include "umbra/core/error.h"
#include "umbra/core/safety.h"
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
  RenderNodeFigures figures;
  // Whether it has been accepted yet.
  enum class State : std::uint8_t { kJoining, kAccepted };
  State state = State::kJoining;
  // The devices that fit the current frame, once it has committed it.
  std::optional<std::uint32_t> fit;

  // How the coordinator's lines name it: "render node 2 (render-02)", or
  // "render node 2 (joining)" before it says its host.
  [[nodiscard]] std::string Name() const;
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
    // `member`, accepted, is lost: its connection closed or failed.
    kLost,
  };
  Kind kind = Kind::kNone;
  // The render node; null for kNone.
  Member* UMBRA_NULLABLE member = nullptr;
  // The message, for kMessage: its payload valid until the next Next.
  cluster::Received received;
};

// The render nodes of a run, as above. Not thread-safe but for its
// listener's thread, which is its own.
class Members {
 public:
  // The render nodes that connect to `listener`, each sent `run`, its
  // current frame updated by SetCurrentFrame, and accepted when its stage's
  // identity is `identity`; `listener` outlives it. Starts accepting at
  // once.
  Members(cluster::Listener& listener UMBRA_LIFETIME_CAPTURE_BY_THIS,
          remote::RunMessage run, render::StageIdentity identity);
  Members(const Members&) = delete;
  Members& operator=(const Members&) = delete;
  Members(Members&&) = delete;
  Members& operator=(Members&&) = delete;
  // Stops accepting, and closes every connection.
  ~Members();

  // The frame in progress, which the run sent to a render node that
  // connects from now on names.
  void SetCurrentFrame(std::uint32_t frame) { run_.current_frame = frame; }

  // Sends the run to each render node that has connected since, then looks
  // at the next connection in turn that has a message, and gives what it
  // means for the run; a joining render node's join, or leave, it deals
  // with itself, and gives kJoined when it accepts it. Waits a moment when
  // no connection has anything. Fails with the listener's error when it
  // fails.
  [[nodiscard]] std::expected<MemberEvent, core::Error> Next();

  // The render node of number `number`, accepted; null when there is none.
  [[nodiscard]] Member* UMBRA_NULLABLE Find(std::uint32_t number) const;

  // The render nodes accepted, in the order they joined.
  [[nodiscard]] const std::vector<Member*>& accepted() const
      UMBRA_LIFETIMEBOUND {
    return accepted_;
  }

  // The render nodes refused, or unable to open the stage.
  [[nodiscard]] const std::vector<TurnedAway>& turned_away() const
      UMBRA_LIFETIMEBOUND {
    return turned_away_;
  }

  // Ends the run: says so to each render node accepted (kEnd), and closes
  // every connection.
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

  cluster::Listener* listener_;
  remote::RunMessage run_;
  render::StageIdentity identity_;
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
  // Accepts; declared last, so that it stops before what it uses goes.
  std::jthread accepting_;
};

}  // namespace umbra::coordinator

UMBRA_ASSUME_NONNULL_END

#endif  // UMBRA_COORDINATOR_MEMBERS_H_
