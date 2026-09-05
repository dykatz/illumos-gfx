# Gfx Tests

The test directory is reserved for the Gate B contract suite. Tests require an
illumos execution environment and are not run on this host.

The first runnable cases are: duplicate provider registration, independent
node opens, duplicated descriptor behavior, wrong-node requests, unsupported
ioctls, registration cleanup, and provider withdrawal. The open-file identity
mechanism is not implemented yet, so the independent-open and dup cases remain
BLOCKED rather than passing by implication.
