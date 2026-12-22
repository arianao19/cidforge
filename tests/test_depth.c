#include "import.h"

#undef NDEBUG // checks have side effects: never compile them out
#include <assert.h>
#include <stdio.h>

// Built with -DCF_DEPTH_MAX=3: import must not make a tree deeper than the
// reader takes. Fanout 2, one-byte chunks: 8 leaves sit 3 levels below the
// root, 9 would sit 4.

static int sink(void *ctx, const cf_cid *cid, const uint8_t *block,
                size_t len)
{
    (void)ctx;
    (void)cid;
    (void)block;
    (void)len;
    return CF_OK;
}

static int import(size_t size)
{
    cf_import im;
    assert(!cf_import_init(&im, 1, 2, sink, NULL));
    int err = CF_OK;
    for (size_t i = 0; i < size && !err; i++)
        err = cf_import_write(&im, "x", 1);
    cf_cid root;
    uint64_t got;
    if (!err)
        err = cf_import_finish(&im, &root, &got);
    cf_import_free(&im);
    return err;
}

int main(void)
{
    assert(CF_DEPTH_MAX == 3);
    assert(import(8) == CF_OK);
    assert(import(9) == CF_E_DEPTH);
    puts("test_depth: ok");
    return 0;
}
