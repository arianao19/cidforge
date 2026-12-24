# Changelog

All notable changes are listed here. Dates are UTC. Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## Unreleased

### Added

- CIDs: unsigned varints (minimal only), sha2-256 multihash, codecs raw and dag-pb, CIDv1 in binary and base32 lower, CIDv0 for reading. Anything else is refused with a named error.
- dag-pb and UnixFS Data, encoded and decoded by hand; decoders accept only the canonical form.
- File import matching `ipfs add --cid-version=1` with Kubo's defaults: raw leaves, 262144-byte chunks, balanced DAG of at most 174 links per node. Checked against Kubo 0.43.2 for 12 inputs from 0 bytes to 50 MB, one to four levels deep.
- Block store: one file per block under `blocks/XY/` (all 1024 shards made with the store), written by temp file, sync and rename; every read re-hashes the block; a sweep removes only its own temp files left by a crash; symbolic links are never followed.
- File DAG reader: checks every node's sizes before writing its bytes, bounded depth and memory.
- `cidforge add`, `cat`, `verify [CID]`, `block get`, `block put`, with documented exit codes.
- Tests: unit tests per module, a fuzz test of every decoder, corruption, truncation, crash and read-only store tests, `test_cli.sh`; `kubo_check.sh` compares with Kubo in Docker both ways.
- CI workflow for Ubuntu, macOS, FreeBSD and Windows (UCRT64).
- `cidforge serve`: raw block responses of the IPFS trustless gateway over plain HTTP/1.1 (GET and HEAD of `/ipfs/{cid}` with `?format=raw` or the raw `Accept`, the probe path, 304, 412). Single threaded, 64 connections, bounded heads and timeouts, loopback by default.
- `cidforge fetch`: copies a file DAG's missing or damaged blocks from configured peers in order, storing a block only if it hashes to its CID; refuses wrong content types, chunked or oversize bodies, bad `Content-Length` and short reads. Works against Kubo's gateway.
- `http.c`: hostile-input request and response head parsers; `test_http` checks them by hand and with a fixed-seed fuzz test. `test_peer` plays lying and stalling peers for `test_cli.sh`; `kubo_net.sh` checks fetch and serve against Kubo 0.43.2 in Docker.
- Windows: Winsock sockets through `os_win.c`.
- `fuzz/`: libFuzzer harnesses for varints, multihashes, binary and text CIDs, dag-pb, UnixFS, both HTTP head parsers and the file DAG walk, each checking round trips and other invariants; seed corpora; `make fuzz` and `make fuzz-run`. `make test` replays the corpora through `fuzz/standalone.c` on every platform; CI runs each harness for 60 s.
- `cidforge --version`, a manual page and `make install`.
- DESIGN.md says what stays compatible between versions; a store written by the first version is part of the tests.
- CI jobs for OpenBSD, NetBSD, Alpine and s390x; README.md has the build options for older systems.

### Changed

- The Makefile passes `-pedantic`; GCC before 4.8 does not know `-Wpedantic`.
- `serve --listen [::]:PORT` takes IPv6 only on every system; Linux and macOS also took IPv4.

### Fixed

- `add`, `block put` and `fetch` made 1024 directories in a directory before refusing it for its `VERSION`.
- `add` and `block put` created a store even when the input could not be read or was refused.
- An error of `add` or `fetch` could be printed with the reason of a later `close`.
- README.md said symbolic links in a store are never followed; one in the place of a shard directory is.
