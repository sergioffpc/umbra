# identity

The `identity` module holds what names a thing and does nothing else: a value
that compares with another of its kind, and that no arithmetic applies to
(`docs/adr/0069-quantities-carry-their-unit.md`, rules 3 and 9). The numbers
that measure, count or number things in a sequence are `quantity`'s.

Each header explains its idea in full. This page says where to find what.

The module depends on `core`.

Public headers (`include/umbra/base/identity/`):

- `identity.h`: what an identity is, and those of what renders:
  `RenderNodeId`, `NumaNode` and `CudaOrdinal`. Each is an `enum class` that
  only compares, and is written as its number. The header is host-only.
- `network.h`: what names a machine on a network. `Ipv4Address` is the one
  IPv4 address of umbra. `Port` is an identity, and `HostName` is the name of
  a machine. It also holds the `std::formatter` of each. The header is
  host-only.

The tests are in `tests/base/identity/`.
