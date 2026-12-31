# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""A host's devices, and how many of its GPUs umbra can use, from umbra's own
answer.

The problem. A task of a GPU job must go to a host whose GPUs umbra can use.
The NVIDIA driver shows each GPU as a file, /dev/nvidia0 and so on. But umbra
cannot use every GPU that has one. The GPU may be too old, or the driver may
lack OptiX, the library with which umbra traces rays.

The solution. The agent asks umbra itself. ``umbra devices --json`` prints one
line, such as this one, cut short and broken here to fit:

    {"devices":[{"name":"cpu0","kind":"cpu"},{"name":"gpu0","kind":"gpu"}],
     "unusable_gpus":[{"name":"NVIDIA GeForce RTX 4090",
                       "reason":"older than sm_120"}],
     "gpu_error":null,
     "cpus":[{"name":"cpu0","model":"AMD EPYC 9354","numa_node":0,...}],
     "gpus":[{"name":"gpu0","ordinal":0,"product":"NVIDIA RTX PRO 6000",
              ...,"usable":true,"reason":null},...],
     "driver":"580.82"}

- ``devices`` holds the devices that umbra can render on;
- ``unusable_gpus`` holds the other GPUs, each with why umbra cannot use it;
- ``gpu_error`` says why umbra could not look for GPUs, if it could not;
- ``cpus``, ``gpus`` and ``driver`` describe the hardware: each CPU node, each
  GPU usable or not, and the NVIDIA driver's version. The engine keeps them
  with the host, and ``penumbra host`` shows them (penumbra.models.Devices).

apps/umbra/README.md describes the line. This host has one usable GPU. The
farm's umbra image may be older than the members that describe the hardware.
Its answer then gives the count alone, and the devices stay unknown.
"""

from collections.abc import Sequence
import dataclasses
import json

import pydantic

from penumbra import models

# The arguments of umbra that ask for the line.
ARGUMENTS = ("devices", "--json")


@dataclasses.dataclass(frozen=True)
class Gpus:
    """The GPUs of a host, as umbra sees them."""

    # How many umbra can use.
    usable: int
    # Why umbra cannot use the others, a sentence for each.
    reasons: Sequence[str]
    # The host's devices, or None when umbra's image does not describe them.
    devices: models.Devices | None = None


def read(line: str) -> Gpus:
    """Reads the line of ``umbra devices --json``.

    Raises:
        ValueError: The text is no such line.
    """
    try:
        answer = json.loads(line)
        usable = sum(one["kind"] == "gpu" for one in answer["devices"])
        reasons = [
            f"{gpu["name"] or "a GPU"}: {gpu["reason"]}"
            for gpu in answer["unusable_gpus"]
        ]
        if answer["gpu_error"] is not None:
            reasons.append(answer["gpu_error"])
    except (ValueError, KeyError, TypeError) as error:
        raise ValueError(
            f"umbra's answer is no list of devices: {line}"
        ) from error
    return Gpus(usable, reasons, hardware(answer))


def hardware(answer: dict) -> models.Devices | None:
    """Returns the devices that umbra's answer describes.

    None when the answer does not describe them, or describes them in a form
    that this penumbra does not read, as an umbra image of another release
    may. The count of the GPUs stands all the same.
    """
    if "cpus" not in answer:
        return None
    try:
        return models.Devices.model_validate(answer)
    except pydantic.ValidationError:
        return None
