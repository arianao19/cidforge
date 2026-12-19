// A sha2-256 multihash, read bare (CIDv0) and inside a CIDv1 raw prefix:
// what decodes encodes back to the same bytes.

#include "../cid.h"
#include "fuzz.h"

#include <string.h>

static void check(const uint8_t *p, size_t len, unsigned version)
{
    cf_cid cid;
    if (cf_cid_get(&cid, p, len))
        return;
    CHECK(cf_cid_valid(&cid) && cid.version == version);
    uint8_t again[CF_CID_BIN_MAX];
    CHECK(cf_cid_put(&cid, again) == len && !memcmp(again, p, len));
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size && data[0] == CF_SHA2_256)
        check(data, size, 0);
    if (size > CF_CID_BIN_MAX)
        return 0;
    uint8_t v1[2 + CF_CID_BIN_MAX] = {1, CF_RAW};
    memcpy(v1 + 2, data, size);
    check(v1, 2 + size, 1);
    return 0;
}
