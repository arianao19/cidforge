# cidforge

Content-addressed storage of files in IPFS formats, as a small C library and
a command. A file added with `cidforge add` gets the CID that
`ipfs add --cid-version=1` prints for the same bytes, and its blocks are the
blocks Kubo writes. Blocks live as flat files in a local store; every read
re-hashes the block it reads.

Blocks move between peers the user names, as raw block responses of the
IPFS HTTP trustless gateway: `cidforge serve` answers them, `cidforge fetch`
asks for them, from cidforge or from any trustless gateway such as Kubo's.
There is no DHT, no libp2p and no bitswap.

C11 (also builds as C99), standard library and POSIX only, plus a small
layer for native Windows. No dependencies.

## Build

```sh
make            # cidforge
make test       # unit tests, fuzz test, corpus replay, CLI test
make install    # cidforge and cidforge(1); PREFIX, MANDIR and DESTDIR are honored
```

BSD make and GNU make both work. Variables pass through:

```sh
make test WERROR=-Werror STD=-std=c99
make test CC="cc -fsanitize=address,undefined -fno-sanitize-recover=all -g"
make test CC="cc -m32"
```

Windows: mingw-w64 (UCRT64) from an MSYS2 shell, `make test CC=gcc`.
`fetch` wants Windows 10 version 2004 or later: before it, `WSAPoll` does
not report a refused connect, which then shows as a timeout. The
`.exe` is linked statically and needs only system DLLs.

Older systems hide calls the code needs. These options were enough for the
versions named, and may be for others near them:

```sh
make CPPFLAGS=-D_GNU_SOURCE LDLIBS=-lrt   # Linux with glibc before 2.17
make CPPFLAGS=-D_NETBSD_SOURCE            # NetBSD 5.2, 6.1
make CPPFLAGS=-D__BSD_VISIBLE=1           # FreeBSD 9.3
```

### Fuzzing

`fuzz/fuzz_NAME.c` are libFuzzer harnesses for every decoder of untrusted
bytes: `varint`, `multihash`, `cid_bin`, `cid_text`, `dagpb`, `unixfs`,
`http_request`, `http_response`, and `dag` (the file DAG walk over blocks
held in memory). Besides crashes they check invariants: a decoded value
encodes back to its input, a parsed CID formats and parses back to itself,
a parsed head gives the same answer without the bytes after it.

```sh
make fuzz                     # clang -fsanitize=fuzzer,address,undefined
make fuzz-run FUZZ_TIME=600   # each harness for 600 s from fuzz/corpus/NAME
./fuzz/fuzz_dag fuzz/corpus/dag   # one harness, until stopped
```

A crash is left as `fuzz/crash-NAME-*`; replay it with
`./fuzz/fuzz_NAME FILE`. `make test` builds each harness with
`fuzz/standalone.c` instead of libFuzzer and replays its corpus, so the
seeds run with any compiler on every platform. Add a crashing input to
`fuzz/corpus/NAME/` once it is fixed.

## Usage

```
cidforge [--store DIR] add [--chunk-size N] FILE|-
cidforge [--store DIR] cat CID
cidforge [--store DIR] verify [CID]
cidforge [--store DIR] block get CID
cidforge [--store DIR] block put [--codec raw|dag-pb] FILE|-
cidforge [--store DIR] serve [--listen HOST:PORT]
cidforge [--store DIR] fetch [--timeout S] --peer HOST:PORT [--peer HOST:PORT]... CID
```

The store is `--store DIR`, else `$CIDFORGE_STORE`; there is no default.
`add`, `block put` and `fetch` create it if missing (its parent must exist).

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
- `serve` answers block requests over HTTP on `HOST:PORT`, default
  `127.0.0.1:8080`, until it is killed. Port 0 picks a free port; the
  address is printed to stderr as `listening on HOST:PORT`. It listens on
  one address: of a name with several, such as `localhost`, the first that
  works, so give a numeric one. `[::]` takes IPv6 only, `0.0.0.0` IPv4 only.
- `fetch` walks the file DAG under CID and copies each block that is
  missing from the store, or fails its hash there, from the peers. Peers
  are asked in the order given; each block is stored only if it hashes to
  its CID. Blocks already present are not fetched again, so an interrupted
  fetch resumes where it stopped. `--timeout` (1 to 3600 s, default 30)
  bounds the connect and, separately, each whole response; a retry on a
  new connection gets its own. Name resolution is not bounded by it
  (`getaddrinfo` blocks): give a numeric address for a hard bound. Each peer failure is printed
  to stderr as `PEER: CID: REASON`.

```sh
alice$ cidforge --store ~/blocks serve --listen 127.0.0.1:8080
bob$ ssh -N -L 8080:127.0.0.1:8080 alice &
bob$ cidforge --store ~/blocks fetch --peer 127.0.0.1:8080 bafybei...
cidforge: fetch: 194 blocks, 194 fetched (50009682 bytes) in 2462 ms
```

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

`fetch` exits with the worst answer the peers gave for the block it
stopped at: 3 if one sent bytes that fail the hash, else 4 if one said
404, else 1 (unreachable, timed out, or broke the protocol). 3 also covers
a fetched DAG that fails its checks, as for `cat`.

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

## Network

The wire format is the raw block response of the
[trustless gateway](https://specs.ipfs.tech/http-gateways/trustless-gateway/),
over plain HTTP/1.1 on TCP:

- request: `GET` or `HEAD /ipfs/{cid}`, with `?format=raw` or
  `Accept: application/vnd.ipld.raw` (with a quality above 0); `format`
  wins when both are present.
  `/ipfs/bafkqaaa` is the probe and answers 200 with an empty body.
- response 200: the block bytes, with `Content-Type: application/vnd.ipld.raw`,
  `Content-Length`, `Cache-Control: public, max-age=29030400, immutable`,
  `Etag: "{cid}.raw"`, `Content-Disposition: attachment; filename="{cid}.bin"`,
  `Vary: Accept`, `X-Content-Type-Options: nosniff`, `Date`.
- other answers: 304 for a matching `If-None-Match`; 404 for a block not
  in the store, or 412 with `Cache-Control: only-if-cached`; 400 for a bad
  CID, a path below the CID, another `format`, a request body, a missing
  Host in HTTP/1.1, a Host that is not an authority, or a malformed request; 404 for any other path; 405 for any other
  method; 406 without `format=raw` or the raw `Accept`; 414 and 431 past
  the size limits; 505 for HTTP other than 1.0 and 1.1; 500 if the store's
  copy fails its hash (it is never sent).
- not implemented: CAR responses, paths below a CID, `/ipns/`, ranges,
  deserialized responses, chunked transfer coding, HTTP/2, TLS.

`fetch` sends `GET /ipfs/{cid}?format=raw` with the raw `Accept` and keeps
one connection per peer open until an answer other than a good block. It refuses an answer other than 200 or 404 (a 404 is taken as
not found whatever its body), a status outside 100 to 599, in a 200 a
`Transfer-Encoding`, a missing or malformed `Content-Length`, a length over
2 MiB, a `Content-Type` other than `application/vnd.ipld.raw`, a short body,
and bytes that do not hash to the CID. A peer that sent a wrong block or
broke the protocol is not asked again in that run; one that failed on the
network is skipped after three failures in a row (a 200 or a 404 ends
the run).

Security: the server is plaintext and unauthenticated. Anyone who can
reach it can read every block in the store and learn which CIDs it holds;
anyone on the path can watch the CIDs and the data go by. Integrity does
not depend on the transport: `fetch` stores a block only if it hashes to
the CID it asked for, and the CIDs come from the root down. `serve` binds
to loopback by default. Reach a peer over SSH (`ssh -L`) or WireGuard for
privacy. There is no TLS client: an `https://` gateway needs a local
TLS-terminating proxy or tunnel that `fetch` can reach over plain HTTP.

Limits, in `src/http.h` and `src/net.h`:

- request or response head: 8192 bytes; header fields: 32 in a request,
  64 in a response;
- server: 64 connections at once (more wait in the listen backlog); a
  request head must arrive within 10 s of the connection or of the last
  response; a response that makes no progress for 10 s is dropped;
  keep-alive and pipelined requests are served one at a time per
  connection;
- the server is single threaded: one `poll` loop, and each block is read
  and hashed from disk while the others wait;
- client: one block in flight; connect and each whole response within
  `--timeout`; at most 16 peers.

Speed on loopback (macOS 27.2, Apple M6, store on a USB SSD), the
50 MB file of 194 blocks: `fetch` takes 2.5 s (about 20 MB/s), the same as
`add` of the file from disk (2.3 s), because both wait for each block's
`F_FULLFSYNC`; curl reads all 194 blocks from `serve` over one connection
in 0.18 s (about 280 MB/s, each block re-hashed). More connections or a
pipeline would not help until store writes overlap, so there are none.

## Compatibility with Kubo

`tests/kubo_check.sh` runs Kubo 0.43.2 (`ipfs/kubo:v0.43.2`, image id
`sha256:31b965f24ee4`) in Docker and checks both ways:

- forward: Kubo's root CIDs for the test inputs equal cidforge's. The
  inputs are made by `tests/gen SEED SIZE` from a fixed seed; `tests/test_import.c`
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

`tests/kubo_net.sh` runs the same image with its gateway and checks the network
both ways, on 2026-12-19:

- `cidforge fetch` from Kubo's gateway (port 8080, `?format=raw`): files of
  0, 1, 262144, 262145, 3145729 and 50000000 bytes added with
  `ipfs add --cid-version=1`; every `cat` identical. Kubo answers with
  `Content-Length`, as `fetch` requires.
- inside Kubo's container, busybox `wget` reads every block of those files
  from `cidforge serve`; `ipfs block put` into an empty repository derives
  the same CIDs, and `ipfs cat` gives each input byte for byte. curl checks
  the headers.

Kubo's own HTTP retrieval (`HTTPRetrieval`) is not tested: Kubo uses only
providers with a `/tls/http` address over HTTP/2, found through delegated
routing, and ignores plain `http://` ones. cidforge has neither TLS nor
HTTP/2.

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
- Work for `verify CID`, `cat` and `fetch` grows with the file size the DAG
  declares; a DAG that links one subtree many times is read that many times.
  A few dozen small blocks can so keep them busy for hours, in bounded
  memory: interrupt them, and take CIDs only from people you trust.
- UnixFS fields must be in ascending order with blocksizes unpacked, as
  Kubo writes them; unknown fields are refused. File nodes need a filesize
  that counts their inline data, and links with empty names. dag-pb links
  must be sorted by Name.
- A store holds `VERSION`, `blocks/` with its 1024 shard directories, and
  `tmp/`. A symbolic link in the place of a block or `VERSION` is not
  followed. One in the place of a directory is, by all but `verify`, which
  reports it: do not let others write to the store.
- Network limits: see [Network](#network).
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

CI (`.github/workflows/ci.yml`) is started by hand, with
`gh workflow run ci.yml`: Ubuntu (C11, C99, ASan+UBSan), FreeBSD, and
native Windows on GitHub's
`windows-latest` (mingw-w64 UCRT64, C11 and C99), and each fuzz harness
for 60 s on Ubuntu. On Windows `tests/test_cli.sh`
skips the read-only store and `/dev/full` checks and says so. There are also
jobs for OpenBSD, NetBSD, Alpine (musl) and s390x (big-endian, under QEMU).

All of its jobs passed on 2026-12-24, with FreeBSD 15.2, NetBSD 11.1 and
OpenBSD 8.0. The tests also passed that day under QEMU with Debian 13's
cross compilers on 32-bit PowerPC (big-endian), 32-bit ARM and riscv64.

With the options under [Build](#build) and each system's own compiler, the
tests also passed on Debian 4, 5, 6 and 7 (glibc 2.3.6 to 2.13, GCC 4.1 to
4.7), NetBSD 5.2.3 and 6.1.5, and FreeBSD 9.3, all amd64 under QEMU. Hashing
was about seven times slower with GCC 4.1 than with 4.4. macOS needs 10.12
for `clock_gettime`.

Filesystems: `add`, `cat`, four writers at once and `verify` worked on ext2,
ext3, F2FS, JFS, NILFS2, NTFS (ntfs3), tmpfs, overlayfs, ZFS, NFS 3 and 4.2,
SMB 3, FAT32 and exFAT on Linux, and on FAT32 and exFAT on macOS. The store
and command-line tests pass on these, and on HFS+ and case-sensitive APFS,
with three exceptions: on FAT32 and exFAT they need links, FIFOs or file names they do not have, and over SMB a
damaged block cannot be repaired while another program has it open.

After a power loss, what `add` finished is safe only if the system passes
`fsync` on to the disk. In simulations ext4, XFS, Btrfs, ZFS on FreeBSD and
FFS on NetBSD mounted with `-o log` kept everything. These did not:

- FreeBSD UFS, and NetBSD FFS without `log`: `fsync` leaves the data in the
  disk's write cache. Turn that cache off, or use ZFS or `log`.
- OpenBSD FFS2: `fsck` can remove files made in the last seconds, whatever
  program wrote and synced them. Running `sync` after `add` prevented it. The
  disk's cache is not flushed either.

## Files

| File | What |
|---|---|
| `src/cid.c`, `src/cid.h` | varint, multihash, CIDs, base32, base58 (CIDv0), error codes, limits |
| `src/sha256.c`, `src/sha256.h` | SHA-256 |
| `src/dagpb.c`, `src/dagpb.h` | dag-pb and UnixFS encode and decode |
| `src/import.c`, `src/import.h` | chunker and balanced DAG builder |
| `src/fdio.c`, `src/fdio.h` | whole reads and writes on a descriptor |
| `src/store.c`, `src/store.h` | block store |
| `src/dag.c`, `src/dag.h` | file DAG reader for `cat` and `verify` |
| `src/http.c`, `src/http.h` | HTTP request and response head parsers |
| `src/net.c`, `src/net.h` | sockets, `serve` and `fetch` |
| `src/cidforge.c` | the command |
| `cidforge.1` | its manual page |
| `src/os.h`, `src/os_win.c` | POSIX calls and sockets on Windows |
| `tests/test_*.c`, `tests/test_cli.sh` | tests; `tests/gen.c`, `tests/testgen.h` make the test inputs; `tests/test_peer.c` plays peers that lie |
| `fuzz/` | libFuzzer harnesses, their seed corpora, `standalone.c` to replay them without libFuzzer |
| `tests/kubo_check.sh`, `tests/kubo_net.sh` | the Kubo comparisons, formats and network (need Docker; not in `make test`) |

See [DESIGN.md](DESIGN.md) for the on-disk layout, the failure model and what
stays compatible between versions.

## License

ISC. See [LICENSE](LICENSE).
