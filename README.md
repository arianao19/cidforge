# cidforge

Content-addressed storage of files in IPFS formats, as a small C library and
a command. A file added with `cidforge add` gets the CID that
`ipfs add --cid-version=1` prints for the same bytes, and its blocks are the
blocks Kubo writes. Blocks live as flat files in a local store; every read
re-hashes the block it reads.

Phase 1, this code, is local only: no network, no DHT, no libp2p. Phase 2
will move verified blocks between configured peers; the store and the import
interface (a callback per block) are shaped for it, but there is no network
code yet.

C11 (also builds as C99), standard library and POSIX only, plus a small
layer for native Windows. No dependencies.

## Build

```sh
make            # cidforge
make test       # unit tests, fuzz test, CLI test
```

BSD make and GNU make both work. Variables pass through:

```sh
make test WERROR=-Werror STD=-std=c99
make test CC="cc -fsanitize=address,undefined -fno-sanitize-recover=all -g"
make test CC="cc -m32"
```

Windows: mingw-w64 (UCRT64) from an MSYS2 shell, `make test CC=gcc`. The
`.exe` is linked statically and needs only system DLLs.

## Usage

```
cidforge [--store DIR] add [--chunk-size N] FILE|-
cidforge [--store DIR] cat CID
cidforge [--store DIR] verify [CID]
cidforge [--store DIR] block get CID
cidforge [--store DIR] block put [--codec raw|dag-pb] FILE|-
```

The store is `--store DIR`, else `$CIDFORGE_STORE`; there is no default.
`add` and `block put` create it if missing (its parent must exist).

```sh
$ export CIDFORGE_STORE=$HOME/blocks
$ cidforge add photo.jpg
bafybei...
$ cidforge cat bafybei... > copy.jpg
$ cidforge verify
cidforge: verify: 812 blocks, all intact
```

- `add` imports a file (or stdin) and prints its root CID.
  `--chunk-size` is 1 to 1048576 bytes, default 262144.
- `cat` writes the file to stdout. Each block is re-hashed and each node's
  sizes checked before any of its bytes are written, so on error stdout
  holds a correct prefix of the file and the exit code is not 0.
- `verify` with no CID removes temp files left by a crash, re-hashes every
  block in the store and lists each problem on stdout as `NAME: REASON`.
  With a CID it reads that file's DAG and lists every bad or missing block.
- `block get` writes one block; `block put` stores one (default codec raw;
  dag-pb blocks must decode) and prints its CID.

CIDs print as CIDv1 base32. CIDv0 (`Qm...`) is accepted wherever a CID is
read and names the same dag-pb block.

### Exit codes

| Code | Meaning |
|---:|---|
| 0 | success |
| 1 | error: I/O, permissions, no store, out of memory, a CID that is not a file |
| 2 | usage: bad arguments, malformed CID text |
| 3 | bad data: a block fails its hash, does not decode, or a DAG's sizes disagree |
| 4 | a block the command needs is not in the store |

`verify` exits 3 if it found a bad block or a file that is not a block,
else 4 if it found a missing block, else 1 if a block could not be read.

## Formats

Supported:

- unsigned varint, minimal encoding only, at most 9 bytes (63 bits);
- multihash sha2-256 (0x12) with a 32-byte digest;
- codecs raw (0x55) and dag-pb (0x70);
- CIDv1 in binary and in multibase base32 lower (`b`); CIDv0 for reading;
- dag-pb PBNode and PBLink, canonical form only (Links before Data, fields
  in order, minimal varints);
- UnixFS Data: File and legacy Raw nodes are read; File nodes are written.

Import matches `ipfs add --cid-version=1` with Kubo's defaults: raw leaves,
fixed-size chunks of 262144 bytes, balanced layout, at most 174 links per
node, sha2-256. An empty file is one empty raw block; a file of one chunk is
that raw block.

Not supported, and refused with an error: other multibases (base58btc
CIDv1, base32 upper, hex, ...), other hashes (identity, sha2-512, blake3,
...), other codecs (dag-cbor, dag-json, ...), UnixFS directories, HAMT
shards, symlinks and metadata nodes, the trickle layout and content-defined
chunkers on import, CAR files, inline CIDs.

Directories are out of scope for phase 1: importing them in a form Kubo
agrees with needs the directory layout, link names, sorting and HAMT
sharding past a size threshold, which is not trivial.

## Compatibility with Kubo

`kubo_check.sh` runs Kubo 0.43.2 (`ipfs/kubo:v0.43.2`, image id
`sha256:31b965f24ee4`) in Docker and checks both ways:

- forward: Kubo's root CIDs for the test inputs equal cidforge's. The
  inputs are made by `gen SEED SIZE` from a fixed seed; `test_import.c`
  holds Kubo's CIDs and rebuilds the inputs, so no large file is committed;
- reverse: every block cidforge wrote goes into an empty Kubo repository
  with `ipfs block put`; Kubo derives the same CIDs, and `ipfs cat` of each
  root gives the input byte for byte. Phase 1 has no CAR writer;
- CIDv0: Kubo's default import (CIDv0, dag-pb leaves) of a 175-chunk file,
  moved over as blocks, reads back identically with `cidforge cat Qm...`.

Results on 2026-12-19, all equal:

| Input | Chunk | Links | Root CID |
|---|---:|---:|---|
| empty | 262144 | 174 | `bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku` |
| 1 byte | 262144 | 174 | `bafkreigpvygueshxcqxxwf7ye3gxuumsqdrrev3wsduvpaynepopgwr774` |
| 262144 bytes | 262144 | 174 | `bafkreiguxnxxlhspokdwjxhsn2enlnng7g6vnbh33sbx7f5qkm2jqpu2ly` |
| 262145 bytes | 262144 | 174 | `bafybeiakbxiagprelr65u75xrdgxoabj3a2ltpjofqwbfsi2wnlhy2h2bq` |
| 174 leaves (45613056 bytes) | 262144 | 174 | `bafybeigryh4a2sjzepzyc6es63w4qglnktfzurjissqhl7uatamnjplcmy` |
| 175 leaves, two levels | 262144 | 174 | `bafybeig3uh73bhin4o5fmb62byi7e24xsvoircolxpde2qqk4fghahonsq` |
| 50000000 bytes (seed 2) | 262144 | 174 | `bafybeigsmk7xvouicp7p552d53lbv43azvj4oazewc4rhy6mtgma7vhxka` |
| 30276 (174 x 174) leaves | 1 | 174 | `bafybeifgx6pakyae3lltlx2qzvkftcnw5xucxxotqkcrt5dqhicngbeqge` |
| 30277 leaves, three levels | 1 | 174 | `bafybeibcnadfvtfholb3jggfn5vwqx4glgpyqel6xqhtq3xkzfa43y4c4e` |
| 10 leaves, three levels | 1 | 3 | `bafybeibmd24ylevbrze3iuas7hvyehs3b4yoo2cvo4ivv4qt42vyksesau` |
| 28 leaves, four levels | 1 | 3 | `bafybeie7tzwdchub4tdumxlghic5mmludquomq34vaj2s4q3vmanoby6sy` |
| 3145729 bytes | 1048576 | 174 | `bafybeicnwesctnkqagfdnci2ynlpplbuv3ksgpqshbysnrv2xzgpji77dy` |

Reverse: 811 blocks put, 10 files read back identically. CIDv0: 178 blocks.

## Limits

- Blocks: 2 MiB at most (`CF_BLOCK_MAX`), on put and on read.
- Chunks: 1 to 1048576 bytes. Links per node on import: 174 (the library
  takes 2 to 1024).
- DAG depth: 32 levels below the root (`CF_DEPTH_MAX`), on read and on
  import (only reachable on import with a fanout far below 174). Reading
  holds one block per level: 66 MiB in the worst case, a few hundred KiB
  for files cidforge or Kubo made.
- Import memory: one chunk plus 174 links per tree level.
- A file node whose child holds 0 bytes is refused, so the work of reading
  a DAG stays proportional to the bytes it yields. Kubo never writes one.
- Work for `verify CID` and `cat` grows with the file size the DAG declares;
  a DAG that links one subtree many times is read that many times.
- UnixFS fields must be in ascending order with blocksizes unpacked, as
  Kubo writes them; unknown fields are refused. File nodes need a filesize
  that counts their inline data, and links with empty names. dag-pb links
  must be sorted by Name.
- A store holds `VERSION`, `blocks/` with its 1024 shard directories, and
  `tmp/`. Symbolic links inside it are never followed.
- Several processes may add to one store at once: each block is one
  rename. `verify` may run alongside them; it removes only its own temp
  files (`tmp/PID.SEQ`) that no writer holds.

## Tested platforms

`make test` with `WERROR=-Werror`, on 2026-12-19:

| Platform | Compiler | Modes |
|---|---|---|
| macOS 27.2, arm64 | Apple clang 21 | C11, C99, ASan+UBSan |
| macOS 27.2, arm64 | GCC 15 (MacPorts) | C11, C99 |
| Debian 12, aarch64 (Raspberry Pi) | GCC 12.2 | C11, C99, ASan+UBSan |
| FreeBSD 15.1, amd64 | clang 19.1 | C11, C99 (BSD make and GNU make), `-m32` C11 and C99, ASan+UBSan |

CI (`.github/workflows/ci.yml`) runs the same on every push: Ubuntu and
macOS (C11, C99, ASan+UBSan), FreeBSD, and native Windows on GitHub's
`windows-latest` (mingw-w64 UCRT64, C11 and C99). On Windows `test_cli.sh`
skips the read-only store and `/dev/full` checks and says so. Big-endian
(s390x): not run; all multi-byte values are built and read a byte at a time.

## Files

| File | What |
|---|---|
| `cid.c`, `cid.h` | varint, multihash, CIDs, base32, base58 (CIDv0), error codes, limits |
| `sha256.c`, `sha256.h` | SHA-256 |
| `dagpb.c`, `dagpb.h` | dag-pb and UnixFS encode and decode |
| `import.c`, `import.h` | chunker and balanced DAG builder |
| `store.c`, `store.h` | block store |
| `dag.c`, `dag.h` | file DAG reader for `cat` and `verify` |
| `cidforge.c` | the command |
| `os.h`, `os_win.c` | POSIX calls on Windows |
| `test_*.c`, `test_cli.sh` | tests; `gen.c`, `testgen.h` make the test inputs |
| `kubo_check.sh` | the Kubo comparison (needs Docker; not in `make test`) |

See [DESIGN.md](DESIGN.md) for the on-disk layout and the failure model.

## License

ISC. See [LICENSE](LICENSE).
