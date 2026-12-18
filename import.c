#include "import.h"

#include <stdlib.h>
#include <string.h>

int cf_import_init(cf_import *im, size_t chunk_size, size_t max_links,
                   cf_put_fn put, void *ctx)
{
    memset(im, 0, sizeof *im);
    if (!chunk_size || chunk_size > CF_CHUNK_MAX || max_links < 2 ||
        max_links > CF_LINKS_MAX)
        return im->err = CF_E_TOOBIG;
    im->chunk_size = chunk_size;
    im->max_links = max_links;
    im->put = put;
    im->ctx = ctx;
    // A link is at most 53 bytes, a blocksize field 11: see cf_pb_encode.
    im->ufs_cap = 32 + 11 * max_links;
    im->node_cap = im->ufs_cap + 16 + 53 * max_links;
    im->chunk = malloc(chunk_size);
    im->ufs = malloc(im->ufs_cap);
    im->node = malloc(im->node_cap);
    if (!im->chunk || !im->ufs || !im->node)
        return im->err = CF_E_NOMEM;
    return CF_OK;
}

void cf_import_free(cf_import *im)
{
    for (size_t i = 0; i < CF_LEVELS; i++) {
        free(im->level[i].links);
        free(im->level[i].sizes);
    }
    free(im->chunk);
    free(im->ufs);
    free(im->node);
    memset(im, 0, sizeof *im);
}

static int push(cf_import *im, size_t lvl, const cf_cid *cid, uint64_t tsize,
                uint64_t fsize);

// Turns the links of level lvl into one node, linked from level lvl + 1.
static int flush(cf_import *im, size_t lvl)
{
    cf_level *l = &im->level[lvl];
    uint64_t filesize = 0, tsize = 0;
    for (size_t i = 0; i < l->n; i++) {
        if (l->sizes[i] > UINT64_MAX - filesize ||
            l->links[i].tsize > UINT64_MAX - tsize)
            return CF_E_TOOBIG;
        filesize += l->sizes[i];
        tsize += l->links[i].tsize;
    }
    size_t ulen = cf_unixfs_file(im->ufs, im->ufs_cap, filesize, l->sizes,
                                 l->n);
    size_t len = ulen ? cf_pb_encode(im->node, im->node_cap, l->links, l->n,
                                     im->ufs, ulen, true)
                      : 0;
    if (!len || len > UINT64_MAX - tsize)
        return CF_E_TOOBIG;
    cf_cid cid;
    cf_cid_of(&cid, CF_DAG_PB, im->node, len);
    int err = im->put(im->ctx, &cid, im->node, len);
    if (err)
        return err;
    l->n = 0;
    // Tsize: the encoded node plus everything below it, as Kubo counts it.
    return push(im, lvl + 1, &cid, tsize + len, filesize);
}

static int push(cf_import *im, size_t lvl, const cf_cid *cid, uint64_t tsize,
                uint64_t fsize)
{
    if (lvl == CF_LEVELS)
        return CF_E_TOOBIG;
    cf_level *l = &im->level[lvl];
    if (!l->links) {
        l->links = calloc(im->max_links, sizeof *l->links);
        l->sizes = calloc(im->max_links, sizeof *l->sizes);
        if (!l->links || !l->sizes)
            return CF_E_NOMEM;
    }
    // Full: its node is complete only now that a sibling follows.
    if (l->n == im->max_links) {
        int err = flush(im, lvl);
        if (err)
            return err;
    }
    cf_pblink *link = &l->links[l->n];
    memset(link, 0, sizeof *link);
    link->cid = *cid;
    link->name = (const uint8_t *)"";
    link->has_name = true; // Kubo writes an empty Name, not none
    link->tsize = tsize;
    link->has_tsize = true;
    l->sizes[l->n++] = fsize;
    if (lvl + 1 > im->nlevels)
        im->nlevels = lvl + 1;
    return CF_OK;
}

static int leaf(cf_import *im)
{
    cf_cid cid;
    cf_cid_of(&cid, CF_RAW, im->chunk, im->used);
    int err = im->put(im->ctx, &cid, im->chunk, im->used);
    if (!err)
        err = push(im, 0, &cid, im->used, im->used);
    im->used = 0;
    im->leaves++;
    return err;
}

int cf_import_write(cf_import *im, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len && !im->err) {
        size_t take = im->chunk_size - im->used;
        if (take > len)
            take = len;
        if (take > UINT64_MAX - im->total)
            return im->err = CF_E_TOOBIG;
        memcpy(im->chunk + im->used, p, take);
        im->used += take;
        im->total += take;
        p += take;
        len -= take;
        if (im->used == im->chunk_size)
            im->err = leaf(im);
    }
    return im->err;
}

int cf_import_finish(cf_import *im, cf_cid *root, uint64_t *size)
{
    if (!im->err && (im->used || !im->leaves))
        im->err = leaf(im);
    // Each level becomes a node of the one above, until one link is left.
    for (size_t lvl = 0; !im->err && lvl < im->nlevels; lvl++) {
        cf_level *l = &im->level[lvl];
        if (lvl + 1 == im->nlevels && l->n == 1) {
            *root = l->links[0].cid;
            *size = im->total;
            return CF_OK;
        }
        if (l->n)
            im->err = flush(im, lvl);
    }
    return im->err ? im->err : CF_E_DAG;
}
