#ifndef CF_DAG_H
#define CF_DAG_H

// Reads a UnixFS file DAG depth first, block by block, re-hashing each one.
// Bytes are written out only after the block holding them passed its hash
// and every check of its node, so on error the output is a correct prefix.
// Memory: one block per level, at most CF_DEPTH_MAX + 1 levels.

#include "store.h"

typedef int (*cf_out_fn)(void *ctx, const uint8_t *p, size_t len);

typedef struct {
    cf_store *store;
    cf_out_fn out; // NULL: check only
    void *out_ctx;
    // Set to report every bad block and go on with its siblings; unset to
    // stop at the first.
    cf_report_fn report;
    void *report_ctx;
    // Set to fill a block that is missing or fails its hash before it is
    // read (cf_fetch_block); unset to read the store only.
    int (*fetch)(void *ctx, const cf_cid *cid);
    void *fetch_ctx;
    // Filled in by the walk.
    cf_cid bad;      // the block of the first error
    int first_err;
    int out_err;     // what out returned when it failed
    uint64_t blocks; // blocks read and checked
    uint64_t problems;
} cf_walk;

// File bytes under root to w->out. Raw roots are files of one block; dag-pb
// roots must be UnixFS File (or legacy Raw) nodes whose sizes add up.
// CF_E_IO and CF_E_NOMEM stop the walk at once; with errno set for CF_E_IO.
int cf_walk_file(cf_walk *w, const cf_cid *root, uint64_t *size);

#endif
