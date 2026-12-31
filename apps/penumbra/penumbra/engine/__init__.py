# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""penumbra's engine. This file owns what the engine is.

The problem. Many users submit jobs to a farm, and many hosts render them.
Something has to know every job and every host, so that each task goes to one
host, and none is forgotten.

The solution. The engine is the one program of the farm that knows. It runs
all the time, on one machine, as ``penumbra engine``. It holds:

- the queue of tasks;
- the hosts;
- the history of every invocation, and what each printed.

It keeps them in a database, and what the invocations printed in files. So
they outlive a restart. The users' commands and the hosts' agents call it
over HTTP
(docs/adr/0055-hosts-run-umbra-in-containers-an-agent-starts.md). The engine
never calls a host. So it needs no access to the hosts, and a host joins the
farm when its agent starts to call.

The package holds these modules:

- ``farm``: the rules by which the engine's state changes: the queue, the
  exit statuses, lost hosts, quarantine, and how long a job is kept. Start
  there;
- ``schema``: the tables of the database;
- ``database``: the connection to the database, which also brings the tables
  up to date as the engine starts (``migrations/``);
- ``output``: what the invocations print, one file each;
- ``api``: the HTTP calls, which hand each request to the farm;
- ``command``: ``penumbra engine``, the command that runs the engine.
"""
