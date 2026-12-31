# A NOLINT for umbra-raw-arithmetic

`custom-umbra-raw-arithmetic` takes no `NOLINT`. Its exceptions are a list
beside its matcher, grouped by reason, and `checks/nolint.py` rejects a
`NOLINT` that names the rule. umbra keeps that design.

## Why this is out of scope

[ADR 0069](../docs/adr/0069-quantities-carry-their-unit.md) decides it, in
rule 10: a new exception to the rule is a new entry in the reviewed list,
with its reason, reviewed with its pull request. A `NOLINT` is one line
beside a declaration, easy to add and easy to miss in a review. A list in
one place shows every exception of the rule at once, and a reviewer sees
each new one as a change to that list.

The many edits of the list in the days after the rule arrived came from the
rule settling and from the first modules being typed. As the raw numbers of
umbra's code become typed, an edit of the list becomes rare.

## Prior requests

- #1645: "Simplify the lint: umbra-raw-arithmetic takes a NOLINT, and its list of exceptions goes"
