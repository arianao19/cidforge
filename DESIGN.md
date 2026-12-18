# cidforge design

## Goal

Store files as IPFS blocks on local disk, so that the CIDs cidforge prints
are the CIDs Kubo prints for the same bytes and settings, and so that no
byte read from the store reaches a caller unless it hashes to the CID that
named it. Phase 2 will move blocks between configured peers; phase 1 has no
network code.

## Modules

| Module | Job | Takes input from |
|---|---|---|
| `cid` | varint, multihash, CID binary and text, errors, limits | disk, command line |
| `sha256` | FIPS 180-4 SHA-256 | |
| `dagpb` | PBNode, PBLink and UnixFS Data, encode and decode | disk |
| `import` | chunker and balanced DAG builder | the file being added |
| `store` | block files: put, get, check, sweep | disk |
| `dag` | file DAG reader for `cat` and `verify` | the store |
| `cidforge.c` | the command | command line |

Import hands each block to a callback (`cf_put_fn`); the store is one
callback, a test sink that only hashes is another, and a phase 2 sender can
be a third. Readers take a `cf_store`; a phase 2 fetcher fills the same
store, and the reader re-hashes whatever it finds there.

## On-disk layout

```
ROOT/VERSION              "cidforge store 1\n"
ROOT/blocks/XY/CID        one block, its bytes and nothing else
ROOT/tmp/PID.SEQ          a block being written
```

- `CID` is the block's CIDv1 in base32 lower, 59 characters
  (`bafkrei...` raw, `bafybei...` dag-pb). A CIDv0 names the same file as
  its CIDv1.
- `XY` is the two characters before the last of the name: flatfs's
  `next-to-last/2`. The last character carries only 3 bits of the digest,
  the two before it 10, so blocks spread over 1024 directories.
- The file holds the block bytes only: no header, no length, no checksum
  besides the name. The name is the checksum.
- Names are all lowercase ASCII, so case-insensitive filesystems (macOS,
  Windows) hold them unchanged.

Why the full CID and not the multihash, as flatfs does: the same bytes as
raw and as dag-pb are different blocks to a reader, and a name that carries
the codec lets `verify` check a file without any outside index.

Why one file per block: a block is written once and never changed, so the
filesystem's own rename is the only atomic step needed, and any tool can
inspect the store. The cost is one inode per block: a 1 GiB file of 256 KiB
chunks is about 4100 files.

## Invariants

1. A file under `blocks/` at a block's name holds that block, whole, or the
   reader treats it as corrupt. Nothing outside `blocks/` is ever read as a
   block.
2. `cf_store_get` returns bytes only after hashing them and comparing the
   digest with the CID asked for. The buffer it hashes is the buffer it
   returns: a file changed after the check cannot change what the caller
   gets.
3. `cf_store_put` hashes the bytes against the CID before writing, so the
   store never holds a block under a wrong name by its own doing.
4. Every decoder takes a pointer and a length and reads nothing outside
   them; every length field is checked against the bytes left before use.
5. A decoder accepts only the canonical encoding: minimal varints, dag-pb
   fields in the order the spec gives, each once. So a decoded node encodes
   back to the same bytes, and one block has one meaning.
6. The DAG reader writes a node's bytes only after the node passed its hash
   and its checks, and after its parent's claim of its size was compared
   with the node's own total. On error, the output so far is a prefix of the
   file the verified nodes describe.
7. Memory is bounded by limits in `cid.h`: `CF_BLOCK_MAX` per block,
   `CF_DEPTH_MAX` levels when reading, `CF_LINKS_MAX` links per level when
   importing.

## Writing a block

1. Hash the bytes; refuse them if they do not match the CID.
2. If the block's file exists and passes its hash, sync `blocks/XY/` and
   stop: blocks are immutable, and the writer that renamed it may not have
   synced yet. If it fails its hash, go on and replace it: `block put` or
   `add` of the good bytes repairs a store.
3. All 1024 shards are made, and `blocks/` synced, when the store is
   made; a writer that found a shard just made by another could not tell
   whether its entry was on disk. A missing shard is made again, and
   `blocks/` synced.
4. Create `tmp/PID.SEQ` with `O_EXCL`, lock it (`F_SETLK`), write, sync
   (`F_FULLFSYNC` on macOS, which `fsync` there does not reach).
   If `F_FULLFSYNC` fails for any reason but lack of support, the write
   fails: a later `fsync` could return 0 for data already lost.
5. Rename it to `blocks/XY/CID`, close it, sync `blocks/XY/`. A close error
   is reported, after the sync.

On Windows the rename is `MoveFileExW` with `MOVEFILE_WRITE_THROUGH`, and
directories are not synced: NTFS journals the rename, and a directory
cannot be flushed without write access to it.

## Failure model

| Event | Result |
|---|---|
| Crash or power loss before the rename | the name does not exist; a temp file may be left in `tmp/` |
| Crash after the rename, before the directory sync | the name may be gone after power loss; the block is simply missing and can be added again |
| Disk returns wrong bytes, or a file is edited or truncated | the hash fails; `cat` and `block get` exit 3 naming the block; `verify` lists it |
| A block is deleted | `cat` exits 4 naming it; `verify CID` lists it |
| A file that is not a block appears under `blocks/` | never read as a block; `verify` lists it |
| Disk full or read-only store | `add` and `block put` exit 1 when they have a block to write (blocks already present need no write); nothing half-written is visible; reads still work |
| A symbolic link in the store | never followed: block files open with `O_NOFOLLOW`; `verify` reports links in `blocks/` and does not sweep a `tmp/` that is one |
| Two writers add the same block | each writes its own temp file; both renames give the same content |

Temp files left by a crash are ignored by every reader. `verify` (of the
whole store) removes them: it removes only a regular file whose name is a
temp name (`PID.SEQ`) and whose lock it can take, which a live writer holds
from create to rename. Anything else in `tmp/` stays. If a sweep
wins the race between a writer's create and its lock, the writer's rename
fails with ENOENT and the writer starts over with a new temp file.

Not covered: a filesystem that reorders a rename before the data it names
despite the sync (the sync is there to forbid that), and corruption of
filesystem metadata itself.

## Import

`ipfs add --cid-version=1` with Kubo's defaults turns a file into:

- leaves: each chunk of 262144 bytes (the last one shorter) as a raw
  block. An empty file is one empty raw block.
- inner nodes: dag-pb with one link per child (Hash = the child's CIDv1,
  Name = empty string, present; Tsize = the child's block size plus all
  Tsizes under it) and Data = UnixFS `{Type: File, filesize, blocksizes}`
  with one blocksize per child: the file bytes under that child. On the
  wire the links come first, then Data.
- the tree: balanced, children filled left to right, at most 174 per node.
  A file of one chunk is that leaf; otherwise the tree has the fewest levels
  that hold all leaves, and the last node of a level may have one child.

The builder keeps one array of up to 174 links per level. A link goes to
level 0 per leaf; when a level is full and one more link arrives, the level
becomes a node, linked from the level above. At the end every level but the
top becomes a node, and the top, now one link, is the root. This yields the
same tree as Kubo's recursive `balanced.Layout`, which `test_import`
checks with Kubo's own CIDs for one, two, three and four levels.

## Reading a file

The reader walks depth first. For each CID it reads and re-hashes the
block, then:

- raw: the bytes are file data;
- dag-pb: the node must decode, hold UnixFS Data of type File (or the
  legacy Raw), have one blocksize per link, no blocksize of 0, and a
  filesize (0 if absent) equal to its inline data plus its blocksizes,
  links with empty names, a 32-bit mode and a valid mtime if present. Its
  inline data
  comes first, then each child in order.

Before a block yields any byte, its total is compared with the blocksize
its parent gave it. A mismatch is reported against the parent: the child
may be correct where other parents use it.

`cat` stops at the first problem. `verify CID` reports each bad or missing
block and goes on with its siblings. Sizes are checked from the top down,
so a bad subtree never makes its ancestors look wrong.

Why refuse a blocksize of 0: without it, a node of 174 links to an empty
subtree, nested 32 deep, would make a walk visit 174^32 nodes while writing
nothing. With it, every leaf visited yields at least one byte, so the work
is at most the output times the depth.

## Error reporting

Library functions return `enum cf_err`; `CF_E_IO` leaves `errno` set. The
command maps them to the exit codes in README.md and names the block or
file concerned in every message.

## Windows

`os.h` and `os_win.c` map the POSIX calls the code makes (open, read,
write, fsync, fcntl locks, rename, mkdir, readdir, ...) to Win32, with
UTF-8 paths and arguments, and binary stdin and stdout. They are a subset
of etherforge's `wirebus/os.h` and `os_win.c` (ISC, same author), plus
`opendir`/`readdir` over `FindFirstFileW`. POSIX builds never include them.
