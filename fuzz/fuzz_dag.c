// The DAG walk over blocks held in memory. Input: one flags byte, then
// blocks, each a 2-byte little-endian length and its bytes; the last takes
// what is left. A CID names block digest[0] % nblocks, hash unchecked, so
// links reach other blocks (and cycles) without sha2-256 preimages. The
// root is block 0. Reads past READS_MAX fail with CF_E_IO, which bounds a
// walk of a cycle.
//
// Checks: the walk ends with a known error, frees every block (ASan), on
// success yields exactly the size it reports, and never yields more.

#include "../dag.c" // so cf_store_get below is the one it calls
#include "fuzz.h"

#include <string.h>

enum { BLOCKS_MAX = 64, READS_MAX = 2000 };

static struct {
    const uint8_t *p[BLOCKS_MAX];
    size_t len[BLOCKS_MAX];
    size_t n, reads;
} mem;

// Replaces store.c, which the harness does not link.
int cf_store_get(cf_store *s, const cf_cid *cid, uint8_t **data, size_t *len)
{
    (void)s;
    if (++mem.reads > READS_MAX)
        return CF_E_IO;
    size_t i = cid->digest[0] % mem.n;
    if (cid->digest[1] == 0xff)
        return CF_E_NOTFOUND; // a missing block
    *len = mem.len[i];
    *data = malloc(*len ? *len : 1);
    if (!*data)
        return CF_E_NOMEM;
    if (*len)
        memcpy(*data, mem.p[i], *len);
    return CF_OK;
}

static uint64_t out_bytes;

static int out(void *ctx, const uint8_t *p, size_t len)
{
    (void)ctx;
    CHECK(len && p);
    out_bytes += len;
    return 0;
}

static unsigned reports;

static void report(void *ctx, const char *name, int err)
{
    (void)ctx;
    CHECK(name[0] == 'b' && err > CF_OK && err <= CF_E_NET);
    reports++;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!size)
        return 0;
    unsigned flags = data[0];
    size_t at = 1;
    mem.n = mem.reads = 0;
    while (mem.n < BLOCKS_MAX && (at < size || !mem.n)) {
        size_t len = size - at;
        if (len >= 2 && mem.n < BLOCKS_MAX - 1) {
            size_t want = (size_t)data[at] | (size_t)data[at + 1] << 8;
            at += 2;
            len = want < size - at ? want : size - at;
        }
        mem.p[mem.n] = data + at;
        mem.len[mem.n++] = len;
        at += len;
    }
    cf_walk w;
    memset(&w, 0, sizeof w);
    w.out = flags & 2 ? NULL : out;
    w.report = flags & 4 ? report : NULL;
    cf_cid root = {1, flags & 1 ? CF_RAW : CF_DAG_PB, {0}};
    out_bytes = reports = 0;
    uint64_t total;
    int err = cf_walk_file(&w, &root, &total);
    CHECK(err >= CF_OK && err <= CF_E_NET);
    CHECK(w.blocks <= mem.reads && mem.reads <= READS_MAX + 1);
    CHECK(out_bytes <= total);
    CHECK(reports == (w.report ? w.problems : 0));
    if (err == CF_OK) {
        CHECK(!w.problems && !w.first_err);
        CHECK(!w.out || out_bytes == total);
        if (root.codec == CF_RAW)
            CHECK(total == mem.len[0] && w.blocks == 1);
    } else if (err != CF_E_IO && err != CF_E_NOMEM) {
        CHECK(w.problems && w.first_err == err);
    }
    return 0;
}
