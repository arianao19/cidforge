#ifndef CF_CID_H
#define CF_CID_H

// Multiformats: unsigned varint, sha2-256 multihash, CIDv1 in binary and in
// multibase base32 lower, CIDv0 for reading. Also the error codes and limits
// every module shares.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum cf_err {
    CF_OK = 0,
    CF_E_IO,          // a system call failed; errno says why
    CF_E_NOMEM,
    CF_E_NOTFOUND,    // the block is not in the store
    CF_E_CORRUPT,     // a stored block does not hash to its CID
    CF_E_TOOBIG,      // over a size limit below
    CF_E_VARINT,      // truncated, over 63 bits, or not minimal
    CF_E_MULTIBASE,   // not base32 lower ('b') or base58btc CIDv0
    CF_E_CID,         // malformed CID bytes
    CF_E_VERSION,     // CID version other than 0 or 1
    CF_E_CODEC,       // codec other than raw or dag-pb
    CF_E_HASH,        // multihash other than sha2-256 with 32 bytes
    CF_E_PB,          // malformed or non-canonical dag-pb
    CF_E_UNIXFS,      // malformed UnixFS data
    CF_E_NOTFILE,     // UnixFS node that is not a file (directory, symlink...)
    CF_E_DAG,         // nodes decode but their sizes disagree
    CF_E_DEPTH,       // DAG deeper than CF_DEPTH_MAX
    CF_E_STORE,       // not a cidforge store, or a file that does not belong
    CF_E_HTTP,        // a peer's response breaks the protocol subset
    CF_E_NET          // a peer cannot be reached, timed out or hung up
};

const char *cf_strerror(int err);

enum {
    CF_RAW = 0x55,
    CF_DAG_PB = 0x70,
    CF_SHA2_256 = 0x12,
    CF_DIGEST = 32,
    CF_CID_BIN_MAX = 36,  // CIDv1: 4 one-byte varints and the digest
    CF_CID_STR_MAX = 64,  // "b" + 58 base32 characters + NUL fits
    CF_VARINT_MAX = 10,   // a uint64_t as a protobuf varint
    // Kubo and bitswap refuse blocks over 2 MiB; so does the store.
    CF_BLOCK_MAX = 2 * 1024 * 1024,
    CF_CHUNK_MAX = 1024 * 1024, // largest chunk Kubo's chunker accepts
    CF_CHUNK_DEFAULT = 262144,
    CF_LINKS_DEFAULT = 174,
    CF_LINKS_MAX = 1024
};

// Levels below the root, on read and on import. Bounds memory when
// reading a DAG: one block per level. A macro so a test can lower it.
#ifndef CF_DEPTH_MAX
#define CF_DEPTH_MAX 32
#endif

typedef struct {
    unsigned version; // 0 or 1
    unsigned codec;   // CF_RAW or CF_DAG_PB; CIDv0 is always CF_DAG_PB
    uint8_t digest[CF_DIGEST];
} cf_cid;

// Writes v in at most CF_VARINT_MAX bytes; returns the count.
size_t cf_varint_put(uint8_t *out, uint64_t v);
// Reads a minimal varint of at most max bytes (9 for multiformats, 10 for
// protobuf) from p[0..len); returns the bytes used, 0 on any error.
size_t cf_varint_get(const uint8_t *p, size_t len, size_t max, uint64_t *v);

// cf_cid_of, cf_cid_get and cf_cid_parse make only valid CIDs: version 1
// with raw or dag-pb, or version 0 with dag-pb. Every function that takes
// a cf_cid from a caller checks it again.
bool cf_cid_valid(const cf_cid *cid);
// CIDv1 of data under codec; CF_E_CODEC unless raw or dag-pb.
int cf_cid_of(cf_cid *cid, unsigned codec, const void *data, size_t len);
bool cf_cid_equal(const cf_cid *a, const cf_cid *b);

// Binary form: 36 bytes for v1, the 34-byte multihash for v0; 0 if invalid.
size_t cf_cid_put(const cf_cid *cid, uint8_t out[CF_CID_BIN_MAX]);
// The whole of p[0..len) must be one CID.
int cf_cid_get(cf_cid *cid, const uint8_t *p, size_t len);

// Text: base32 lower CIDv1 ("b...") or base58btc CIDv0 ("Qm...").
int cf_cid_parse(cf_cid *cid, const char *text);
// Always CIDv1 base32 lower: a CIDv0 prints as the CIDv1 of the same block.
// An invalid CID prints as "".
void cf_cid_format(const cf_cid *cid, char out[CF_CID_STR_MAX]);

#endif
