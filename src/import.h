#ifndef CF_IMPORT_H
#define CF_IMPORT_H

// File import as `ipfs add --cid-version=1` does it: fixed-size chunks as
// raw leaves, then a balanced tree of UnixFS File nodes, each with at most
// max_links children, filled left to right. Streams: memory is one chunk
// plus max_links links per tree level, whatever the file size.

#include "dagpb.h"

// Receives every block as it is made: a node after all its children, so
// inner nodes come between later leaves, and the root last.
typedef int (*cf_put_fn)(void *ctx, const cf_cid *cid, const uint8_t *block,
                         size_t len);

// Leaves are level 0, so the root is at most level CF_DEPTH_MAX: deeper
// trees the reader would refuse.
enum { CF_LEVELS = CF_DEPTH_MAX + 1 };

typedef struct {
    cf_pblink *links;
    uint64_t *sizes; // file bytes under each link
    size_t n;
} cf_level;

typedef struct {
    size_t chunk_size, max_links;
    cf_put_fn put;
    void *ctx;
    uint8_t *chunk;
    size_t used;
    uint64_t total, leaves;
    cf_level level[CF_LEVELS];
    size_t nlevels;
    uint8_t *node, *ufs; // encode buffers
    size_t node_cap, ufs_cap;
    int err; // sticky: once set, every call returns it
} cf_import;

// chunk_size 1..CF_CHUNK_MAX, max_links 2..CF_LINKS_MAX.
int cf_import_init(cf_import *im, size_t chunk_size, size_t max_links,
                   cf_put_fn put, void *ctx);
int cf_import_write(cf_import *im, const void *data, size_t len);
// Writes out the last leaf and the inner nodes. An empty file is one empty
// raw block; a file of one chunk is that raw block.
int cf_import_finish(cf_import *im, cf_cid *root, uint64_t *size);
// Always call, after finish or instead of it.
void cf_import_free(cf_import *im);

#endif
