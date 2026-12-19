// Binary CIDs: one decoded writes back to the input, and its text form
// parses to the same CID.

#include "../cid.h"
#include "fuzz.h"

#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    cf_cid cid, back;
    int err = cf_cid_get(&cid, data, size);
    CHECK(err >= CF_OK && err <= CF_E_NET);
    if (err)
        return 0;
    CHECK(cf_cid_valid(&cid));
    uint8_t again[CF_CID_BIN_MAX];
    CHECK(cf_cid_put(&cid, again) == size && !memcmp(again, data, size));
    char text[CF_CID_STR_MAX];
    cf_cid_format(&cid, text);
    CHECK(text[0] == 'b' && !cf_cid_parse(&back, text));
    CHECK(back.version == 1 && cf_cid_equal(&cid, &back));
    return 0;
}
