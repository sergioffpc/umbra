# identity

The `identity` module holds what identifies a thing: a value that only
compares, and that no arithmetic applies to
(`docs/adr/0069-quantities-carry-their-unit.md`, rules 3 and 9). The
numbers that carry a unit or a role are `quantity`'s.

The module depends on `core`.

Public headers (`include/umbra/base/identity/`):

- `identity.h`: `RenderNodeId`, `NumaNode` and `CudaOrdinal`, and what an
  identity is. Each is an `enum class` that only compares, and is written
  as its number. The header is host-only.
- `network.h`: `Ipv4Address`, the one IPv4 address of umbra, `Port`, an
  identity, and `HostName`, the name of a machine. It also holds the
  `std::formatter` of each. The header is host-only.

The tests are in `tests/base/identity/`.
