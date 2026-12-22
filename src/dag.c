#include "dag.h"
#include "dagpb.h"

#include <stdlib.h>

enum {
    SUBTREE = -1, // a block below failed and was reported already
    OUTPUT = -2   // w->out failed; its error is in w->out_err
};

static int fail(cf_walk *w, const cf_cid *cid, int err)
{
    if (!w->first_err) {
        w->first_err = err;
        w->bad = *cid;
    }
    w->problems++;
    if (w->report) {
        char name[CF_CID_STR_MAX];
        cf_cid_format(cid, name);
        w->report(w->report_ctx, name, err);
    }
    return err;
}

static bool fatal(int err)
{
    return err == CF_E_IO || err == CF_E_NOMEM || err == OUTPUT;
}

// Nothing after the first problem: bytes past a missing block would not
// be a prefix of the file.
static int emit(cf_walk *w, const uint8_t *p, size_t len)
{
    if (!w->out || !len || w->first_err)
        return CF_OK;
    w->out_err = w->out(w->out_ctx, p, len);
    return w->out_err ? OUTPUT : CF_OK;
}

// Checks a dag-pb file node: its UnixFS sizes must add up, and no child may
// be empty, so the work of a walk stays proportional to the bytes it yields.
// *total is the file bytes under the node.
static int file_node(const uint8_t *block, size_t len, cf_pbnode *n,
                     cf_unixfs *u, uint64_t *total)
{
    int err = cf_pb_decode(n, block, len);
    if (err)
        return err;
    if (!n->has_data)
        return CF_E_UNIXFS;
    if ((err = cf_unixfs_decode(u, n->data, n->data_len)))
        return err;
    if (u->type != CF_UFS_FILE && u->type != CF_UFS_RAW)
        return CF_E_NOTFILE;
    if (u->nsizes != n->nlinks)
        return CF_E_DAG;
    uint64_t size;
    size_t at = 0;
    *total = u->data_len;
    while (cf_unixfs_size(u, &at, &size)) {
        if (!size || size > UINT64_MAX - *total)
            return CF_E_DAG;
        *total += size;
    }
    // An absent filesize is 0, as protobuf reads it: inline data needs one.
    if (u->filesize != *total)
        return CF_E_DAG;
    cf_pblink link;
    at = 0;
    while (cf_pb_link(n, &at, &link))
        if (link.name_len)
            return CF_E_UNIXFS; // file links have empty names
    return CF_OK;
}

// expect: the bytes the parent says are under cid, checked before any is
// written, so what a block yields always matches its parent's claim. A
// mismatch is the parent's: the child may be right for other parents.
static int walk(cf_walk *w, const cf_cid *cid, const cf_cid *parent,
                uint64_t expect, unsigned depth, uint64_t *produced)
{
    *produced = 0;
    if (depth > CF_DEPTH_MAX)
        return fail(w, parent, CF_E_DEPTH);
    uint8_t *block;
    size_t len;
    int err = cf_store_get(w->store, cid, &block, &len);
    if (w->fetch && (err == CF_E_NOTFOUND || err == CF_E_CORRUPT) &&
        !(err = w->fetch(w->fetch_ctx, cid)))
        err = cf_store_get(w->store, cid, &block, &len);
    if (fatal(err)) {
        w->bad = *cid; // not a problem with the block, but name it
        return err;
    }
    if (err)
        return fail(w, cid, err);
    w->blocks++;
    uint64_t total = len;
    cf_pbnode n;
    cf_unixfs u;
    if (cid->codec == CF_DAG_PB &&
        (err = file_node(block, len, &n, &u, &total))) {
        free(block);
        return fail(w, cid, err);
    }
    if (parent && total != expect) {
        free(block);
        return fail(w, parent, CF_E_DAG);
    }
    if (cid->codec == CF_RAW) {
        err = emit(w, block, len);
        *produced = len;
        free(block);
        return err;
    }
    err = emit(w, u.data, u.data_len);
    *produced = u.data_len;
    size_t link_at = 0, size_at = 0;
    cf_pblink link;
    uint64_t size, got;
    bool below = false;
    while (!err && cf_pb_link(&n, &link_at, &link) &&
           cf_unixfs_size(&u, &size_at, &size)) {
        err = walk(w, &link.cid, cid, size, depth + 1, &got);
        if (err && !fatal(err) && w->report) {
            below = true; // reported: go on with the siblings
            err = CF_OK;
        }
        *produced += got;
    }
    free(block);
    return err ? err : below ? SUBTREE : CF_OK;
}

int cf_walk_file(cf_walk *w, const cf_cid *root, uint64_t *size)
{
    w->first_err = w->out_err = CF_OK;
    w->blocks = w->problems = 0;
    *size = 0;
    // Links are checked when decoded; only the root comes from the caller.
    if (!cf_cid_valid(root))
        return CF_E_CODEC;
    int err = walk(w, root, NULL, 0, 0, size);
    if (err == OUTPUT)
        return w->out_err;
    if (fatal(err))
        return err;
    return w->first_err;
}
