# Contributing

Thanks for helping. Start with [docs/architecture.md](docs/architecture.md)
for how the pieces fit together.

## Setting up

- Windows with Visual Studio 2022 Build Tools (x64) for the game proxy,
  launcher and full test suite. Linux builds the server and unit tests.
- Your own copy of Prison Architect from Steam, at the supported build,
  to run anything in the game.
- Build as described in the [README](README.md#building).

## Tests

- **Everyday pass** before every pull request:
  `ctest --test-dir build -C Release -LE slow -j 6 --output-on-failure`.
  It runs the unit tests and the integration suites, which start real
  servers and headless test clients (`prisonmp_connector`) on localhost.
- **Slow suites** (snapshots, handover, soak) for changes to snapshots,
  checkpoints, handover or transport: drop `-LE slow`.
- **On GitHub** a pull request gets the build and the unit tests. To run every
  suite on a pushed branch, a maintainer starts the "suites" workflow for it:
  `gh workflow run suites.yml --ref BRANCH`.
- One scenario of the snapshot suite:
  `PRISONMP_SCENARIO=NAME build/bin/Release/prisonmp_integration.exe snapshot_transport_suite`
  (`session_transport_suite` takes it too).
- New behavior comes with a test. Unit tests live in `tests/test_*.cpp`
  and register with `PRISONMP_TEST(name)`.

## Rules that keep players safe

- **Game hooks.** Every function the proxy touches goes through a byte
  signature in `shared/include/prisonmp/game_signatures.h` and fails closed
  on a mismatch. Never hard-code an address without one. After adding or
  changing a signature, run `python tools/verify_signatures.py` against
  your copy of the game: each must match exactly once.
- **Protocol.** Any change to a message bumps `kProtocolVersion` and keeps
  every decoder canonical (one encoding per message, every field bounded).
  See [docs/protocol.md](docs/protocol.md).
- **Stock messages.** The per-message rules come from
  [docs/rpc-catalog.md](docs/rpc-catalog.md); regenerate
  `shared/src/stock_rpc_table.inc` with `tools/gen_rpc_policy.py` after
  changing it.
- **Script API.** A new resource function or event goes into
  [docs/resource-api.md](docs/resource-api.md); a unit test checks the
  reference covers the runtime's registry.
- **Sandbox.** Resource code must never reach io, os, debug or module
  loading, and every invocation stays under the instruction and memory
  limits.
- **Warnings are errors** (`/W4 /WX`, `-Wall -Wextra -Werror`) in our code.
- Never commit game files, saves other than the shipped default world,
  crash dumps or secrets (join passwords, tokens, identity
  files).

## Style

Match the surrounding code. Source files use LF line endings, `.bat`
files CRLF. Keep comments for what the code cannot say: why, and what the
game does that is not obvious.

## License

By contributing you agree that your contributions are licensed under the
Apache License 2.0.
