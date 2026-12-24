# SPDX-License-Identifier: Apache-2.0
# Copyright The Umbra Authors
"""Runs a command in a network namespace of its own, with a network for mDNS.

The macro benchmark of a cluster (forge.bench_cluster) runs a coordinator node
and render nodes as umbra processes of one machine. They find one another by
mDNS, questions and answers that a machine sends to all the others of its
local network at once. Sending to many at once is multicast.

The problem. mDNS needs a network interface with multicast. The loopback is
the interface by which a machine talks to itself, and mDNS does not use it. A
machine may have no other, and the benchmark must not send messages on the
host's real network, nor change it.

The solution. Linux can give a process a network of its own: a network
namespace. It has its own interfaces and addresses, apart from the host's. A
new one holds the loopback alone. So this module enters one, and makes the
interface there. The interface is one end of a veth pair: two interfaces of
the kernel, joined so that what enters one leaves the other.

    the host's namespace       the new namespace
  ┌──────────────────────┐   ┌──────────────────────────────────┐
  │ eth0, ...            │   │ lo                               │
  │ never touched        │   │ umbra0 ◀─── veth pair ──▶ umbra1 │
  └──────────────────────┘   │ 10.77.0.1/24                     │
                             │ the command runs here            │
                             └──────────────────────────────────┘

The steps:

1. Enter a new network namespace. That is a right of root, so there are two
   ways:
   a. As root, directly. That needs CAP_SYS_ADMIN, the part of root's rights
      that a container has only when it is started with it, as in CI.
   b. Otherwise, inside a new user namespace, where the user is root and
      stays an ordinary user outside. That needs no privilege where the
      kernel allows unprivileged user namespaces, as in a devcontainer.
2. Refuse to go on unless the namespace holds the loopback alone. Any other
   interface may be the host's, whose network then stays as it is.
3. Create the veth pair, umbra0 and umbra1, over netlink, the messages by
   which a program asks the kernel for network changes. A veth is the one
   kind of link that a container's host always has loaded, since it gives
   the container its own network. umbra0 gets 10.77.0.1/24. Both ends and
   the loopback go up. A veth has multicast from the start.
4. Run the command there, with UMBRA_TEST_INTERFACE=umbra0, and return its
   exit status. A command that signal n ends gives 128 + n, as in a shell.

The namespace ends with the last process in it, and its interfaces end
with it.
"""

from collections.abc import Sequence
import fcntl
import os
import socket
import struct
import subprocess
import sys

from checks import git
from forge import github

# The interface that the cluster's processes use, and its peer.
INTERFACE = "umbra0"
PEER = "umbra1"
# The address of INTERFACE and its network's mask.
ADDRESS = "10.77.0.1"
NETMASK = "255.255.255.0"

# The numbers of the netlink message that creates a link: its type, its flags
# and the types of its attributes. The kernel's headers define them
# (linux/netlink.h, linux/rtnetlink.h, linux/if_link.h, linux/veth.h).
RTM_NEWLINK = 16
NLM_F_REQUEST = 0x1
NLM_F_ACK = 0x4
NLM_F_EXCL = 0x200
NLM_F_CREATE = 0x400
NLMSG_ERROR = 2
IFLA_IFNAME = 3
IFLA_LINKINFO = 18
IFLA_INFO_KIND = 1
IFLA_INFO_DATA = 2
VETH_INFO_PEER = 1
# The kernel's struct ifinfomsg, all zeros: family, type, index, flags and
# change mask. A message about a link starts with it.
IFINFOMSG = struct.pack("BxHiII", socket.AF_UNSPEC, 0, 0, 0, 0)

# The ioctls, the calls that read and set an interface's flags and address
# (linux/sockios.h), and two of the flags (net/if.h).
SIOCGIFFLAGS = 0x8913
SIOCSIFFLAGS = 0x8914
SIOCSIFADDR = 0x8916
SIOCSIFNETMASK = 0x891C
IFF_UP = 0x1
IFF_MULTICAST = 0x1000

# What an error says when the kernel sends no acknowledgement, and how a
# list of interfaces is joined.
NO_ACKNOWLEDGEMENT = "no acknowledgement"
SEPARATOR = ", "


def enter_namespace() -> None:
    """Moves this process into a new network namespace (step 1).

    Raises:
        OSError: The kernel refuses the namespace.
    """
    if os.geteuid() == 0:
        os.unshare(os.CLONE_NEWNET)
        return
    uid, gid = os.getuid(), os.getgid()
    os.unshare(os.CLONE_NEWUSER | os.CLONE_NEWNET)
    # Map root in the namespace to the user outside, as unshare
    # --map-root-user does. setgroups must be denied before the gid map.
    with open("/proc/self/setgroups", "w", encoding="ascii") as setgroups:
        setgroups.write("deny")
    with open("/proc/self/uid_map", "w", encoding="ascii") as uid_map:
        uid_map.write(f"0 {uid} 1")
    with open("/proc/self/gid_map", "w", encoding="ascii") as gid_map:
        gid_map.write(f"0 {gid} 1")


def interfaces() -> list[str]:
    """Returns the names of the namespace's interfaces."""
    return [name for _, name in socket.if_nameindex()]


def attribute(kind: int, payload: bytes) -> bytes:
    """Returns a netlink attribute, padded to 4 bytes.

    An attribute is one named value of a message: its length, its type, then
    the value. The length leaves out the padding.

    Args:
        kind: The attribute's type.
        payload: The attribute's value. A nesting attribute's value is
            itself attributes.
    """
    length = 4 + len(payload)
    return struct.pack("HH", length, kind) + payload + b"\0" * (-length % 4)


def create_veth(name: str, peer: str) -> None:
    """Creates a veth pair, `name` and `peer`, over netlink (step 3).

    Raises:
        StepError: The kernel refuses the pair.
    """
    peer_info = attribute(
        VETH_INFO_PEER, IFINFOMSG + attribute(IFLA_IFNAME, f"{peer}\0".encode())
    )
    link_info = attribute(IFLA_INFO_KIND, b"veth") + attribute(
        IFLA_INFO_DATA, peer_info
    )
    body = (
        IFINFOMSG
        + attribute(IFLA_IFNAME, f"{name}\0".encode())
        + attribute(IFLA_LINKINFO, link_info)
    )
    flags = NLM_F_REQUEST | NLM_F_ACK | NLM_F_CREATE | NLM_F_EXCL
    header = struct.pack("IHHII", 16 + len(body), RTM_NEWLINK, flags, 1, 0)
    with socket.socket(
        socket.AF_NETLINK, socket.SOCK_RAW, socket.NETLINK_ROUTE
    ) as link:
        link.bind((0, 0))
        link.send(header + body)
        answer = link.recv(4096)
    kind = struct.unpack_from("H", answer, 4)[0]
    error = struct.unpack_from("i", answer, 16)[0]
    if kind != NLMSG_ERROR or error != 0:
        raise github.StepError(
            f"cannot create the veth pair {name} and {peer}: "
            f"{os.strerror(-error) if error else NO_ACKNOWLEDGEMENT}"
        )


def ifreq(name: str, payload: bytes) -> bytes:
    """Returns a struct ifreq of `name`, its union holding `payload`."""
    return struct.pack("16s16s", name.encode(), payload)


def sockaddr_in(address: str) -> bytes:
    """Returns the struct sockaddr_in of an IPv4 address, port 0."""
    return struct.pack("HH4s8x", socket.AF_INET, 0, socket.inet_aton(address))


def bring_up(name: str, address: str | None = None) -> None:
    """Brings `name` up with multicast, with `address` if given (step 3)."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as control:
        if address is not None:
            fcntl.ioctl(control, SIOCSIFADDR, ifreq(name, sockaddr_in(address)))
            fcntl.ioctl(
                control, SIOCSIFNETMASK, ifreq(name, sockaddr_in(NETMASK))
            )
        current = fcntl.ioctl(control, SIOCGIFFLAGS, ifreq(name, b""))
        flags = struct.unpack_from("H", current, 16)[0]
        wanted = struct.pack("H", flags | IFF_UP | IFF_MULTICAST)
        fcntl.ioctl(control, SIOCSIFFLAGS, ifreq(name, wanted))


def main(argv: Sequence[str] | None = None) -> int:
    """Runs a command in a new network namespace with umbra0 in it.

    Args:
        argv: The command and its arguments.

    Returns:
        The command's exit status, or 128 + n when signal n ended it; 1 when
        the namespace or its network cannot be made.
    """
    command = list(argv or ())
    if not command:
        github.error("cluster-network: no command to run")
        return 1
    try:
        enter_namespace()
    except OSError as error:
        github.error(
            "cannot enter a network namespace of its own: "
            f"{error.strerror}; it needs CAP_SYS_ADMIN as root, "
            "or unprivileged user namespaces"
        )
        return 1
    found = interfaces()
    if found != ["lo"]:
        github.error(
            "the new network namespace holds more than loopback "
            f"({SEPARATOR.join(found)}); the host's network is left alone"
        )
        return 1
    try:
        create_veth(INTERFACE, PEER)
        bring_up("lo")
        bring_up(PEER)
        bring_up(INTERFACE, ADDRESS)
    except OSError as error:
        github.error(f"cannot set up {INTERFACE}: {error.strerror}")
        return 1
    print(
        f"cluster-network: {INTERFACE} at {ADDRESS} in a network namespace"
        " of its own",
        file=sys.stderr,
        flush=True,
    )
    env = {**os.environ, "UMBRA_TEST_INTERFACE": INTERFACE}
    status = subprocess.run(
        command, cwd=git.REPO_ROOT, env=env, check=False
    ).returncode
    return 128 - status if status < 0 else status
