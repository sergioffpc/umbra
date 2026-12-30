# Dropping or widening the limit of lines of a file

`checks/file_length.py` limits a `.cc` or `.cu` of `src/` and `apps/umbra/`
to 800 lines, and a header to 500, counting every line. umbra keeps that
limit and its rule.

## Why this is out of scope

The limit is a rule of CONTRIBUTING.md, under **Style and lint**, and its
reasons still hold. It counts every line, comments included, because a reader
takes them all in. A file that reaches the limit is split by concept, so that
each file says one thing. A file that is one concept and cannot be split goes
in `EXCEPTIONS` of `checks/file_length.py`, with its reason, where the exception is reviewed with its
pull request.

Counting only the lines of code would let a file grow without bound in its
comments, against the reason the rule exists. Dropping the check would leave
the split by concept to each reviewer. The files that sit at the limit today
are the cases `EXCEPTIONS` is for.

## Prior requests

- #1646: "Simplify the lint: drop or widen the limit of lines of a file"
