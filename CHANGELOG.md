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
