#ifndef CF_STORE_H
#define CF_STORE_H

// Block store: one file per block, named by its CIDv1 in base32, under
// ROOT/blocks/XY/ where XY are the two characters before the last (flatfs
// next-to-last/2). New blocks are written to ROOT/tmp, synced, and renamed
// into place. Every read re-hashes the block. See DESIGN.md.

#include "cid.h"

enum { CF_PATH_MAX = 4096 };

typedef struct {
    char root[CF_PATH_MAX];
    unsigned seq; // temp file names
} cf_store;

// create: make ROOT and its layout if missing (ROOT's parent must exist).
// Without it a missing store is CF_E_STORE with errno ENOENT.
int cf_store_open(cf_store *s, const char *root, bool create);
// Checks data against cid first. A block already present and intact is
// not written again; one that fails its hash is replaced.
int cf_store_put(cf_store *s, const cf_cid *cid, const uint8_t *data,
                 size_t len);
// *data is malloc'd and holds the block only if it hashes to cid; free it.
// CF_E_NOTFOUND if absent, CF_E_CORRUPT if it does not match.
int cf_store_get(cf_store *s, const cf_cid *cid, uint8_t **data, size_t *len);

// Called for each problem: name is a CID, or a path under ROOT for a file
// that is not a block.
typedef void (*cf_report_fn)(void *ctx, const char *name, int err);
// Re-hashes every block. *blocks counts the files checked.
int cf_store_check(cf_store *s, cf_report_fn report, void *ctx,
                   uint64_t *blocks);
// Removes temp files no writer holds (left by a crash between write and
// rename). *kept counts those in use or not removable.
int cf_store_sweep(cf_store *s, unsigned *removed, unsigned *kept);

#endif
