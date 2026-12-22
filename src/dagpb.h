#ifndef CF_DAGPB_H
#define CF_DAGPB_H

// dag-pb (PBNode, PBLink) and the UnixFS Data message it carries, encoded
// and decoded by hand. Decoders take hostile bytes: every length is checked,
// and only the canonical form is accepted, so a decoded node encodes back
// to the same bytes.

#include "cid.h"

typedef struct {
    cf_cid cid;
    const uint8_t *name; // not NUL-terminated
    size_t name_len;
    bool has_name;
    uint64_t tsize;
    bool has_tsize;
} cf_pblink;

typedef struct {
    const uint8_t *links; // the Links fields, back to back
    size_t links_len;
    size_t nlinks;
    const uint8_t *data;
    size_t data_len;
    bool has_data;
} cf_pbnode;

// Links (field 2) then at most one Data (field 1); nothing else. Every link
// is checked here, so cf_pb_link cannot fail afterwards. n points into p.
int cf_pb_decode(cf_pbnode *n, const uint8_t *p, size_t len);
// The link after *at (0 for the first); false past the last.
bool cf_pb_link(const cf_pbnode *n, size_t *at, cf_pblink *link);
// Links before Data, as dag-pb requires. Returns the length, 0 if over cap.
size_t cf_pb_encode(uint8_t *out, size_t cap, const cf_pblink *links,
                    size_t nlinks, const uint8_t *data, size_t data_len,
                    bool has_data);

enum {
    CF_UFS_RAW = 0,
    CF_UFS_DIRECTORY = 1,
    CF_UFS_FILE = 2,
    CF_UFS_METADATA = 3,
    CF_UFS_SYMLINK = 4,
    CF_UFS_HAMT = 5
};

typedef struct {
    unsigned type;
    const uint8_t *data;
    size_t data_len;
    uint64_t filesize;
    bool has_filesize;
    const uint8_t *sizes; // the blocksizes fields, back to back
    size_t sizes_len;
    size_t nsizes;
} cf_unixfs;

// Fields in ascending order, each once except blocksizes (unpacked, as Kubo
// writes them). hashType, fanout, mode and mtime are checked and skipped.
int cf_unixfs_decode(cf_unixfs *u, const uint8_t *p, size_t len);
// The blocksize after *at (0 for the first); false past the last.
bool cf_unixfs_size(const cf_unixfs *u, size_t *at, uint64_t *size);
// Type File with filesize and blocksizes, no Data: an inner node of a file
// whose leaves are raw blocks. Returns the length, 0 if over cap.
size_t cf_unixfs_file(uint8_t *out, size_t cap, uint64_t filesize,
                      const uint64_t *sizes, size_t nsizes);

#endif
