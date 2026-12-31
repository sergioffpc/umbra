# A host gives up an invocation it does not have

This decision revises
docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md. That record
said that the engine takes a task as lost only after L seconds without a
heartbeat. That rule now holds for a silent host alone. A host that answers,
and does not have the invocation, loses it without that wait.

## Why

The engine records an invocation as running before its agent hears of it. In
four cases, the host then never has it, or no longer has it:

- the engine's answer to the agent's call for a task is lost on the network;
- the agent dies before it creates the container;
- the invocation ended with a fault of the host, and the report of the fault
  is lost;
- someone removes the invocation's container while the agent runs.

The agent goes on sending heartbeats, so the host is never silent for L
seconds. Under the rule of ADR 0055, the engine would wait forever. The task
would stay running, and the host would get no other, since a host runs one task
at a time.

L exists for a host that the engine cannot hear. Such a host may still write
into the run directory, so the engine waits until the agent has fenced itself.
A host that says it has no container of the invocation writes nothing. There is
nothing to wait for.

## The decision

- **The engine names the invocation it counts.** Each answer to a heartbeat
  carries the invocation that the engine counts as running on that host.
- **The agent says when the host lacks it.** The agent asks podman for its
  containers. If none is of that invocation, the agent's next heartbeat names
  the invocation as absent. The same follows when someone removes the
  container while the agent runs: once podman answers and does not list it,
  the agent lets go of the invocation and names it as absent, and the rules
  below then end it.
- **The engine then takes the invocation as lost.** It queues the task again,
  first of its job, and counts no retry. A task that a user stopped ends
  stopped instead.
- **The agent claims an absence only when it is sure.** It says nothing while
  podman does not answer. An invocation whose image is being downloaded is not
  absent, and neither is one whose container ended and is still to be reported.
- **A silent host keeps the rule of ADR 0055.** The engine waits L seconds, and
  the agent fences itself after F.

## Considered options

- **End an invocation that a heartbeat does not name.** Rejected: a heartbeat
  sent before a task was taken may arrive after it. It names no invocation, and
  would end the one that has just begun. Naming the absent invocation makes a
  late heartbeat harmless, and costs one more heartbeat.
- **Wait a limited time after the task is taken.** Rejected: a download of an
  image may take longer than any limit that is short enough to be useful.
- **Have the agent confirm each task before it counts as running.** Rejected: a
  confirmation can be lost as well, so the engine would still need a rule for
  an invocation that nobody confirmed.

## Consequences

- A task that its host does not have is back in the queue within a few
  heartbeats, and the host takes tasks again.
- A fault whose report was lost does not count towards the quarantine of its
  host, since the engine never hears of it.
- The heartbeat and its answer each gain a field. They belong to the agents'
  part of the API, which is internal to a release.
