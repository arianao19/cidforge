// cf_varint_get under each limit: a decoded varint is minimal, so writing
// it back gives the bytes read.

#include "../cid.h"
#include "fuzz.h"

#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const size_t limits[] = {1, 5, 9, CF_VARINT_MAX, 64};
    for (size_t i = 0; i < sizeof limits / sizeof *limits; i++) {
        uint64_t v;
        size_t n = cf_varint_get(data, size, limits[i], &v);
        if (!n)
            continue;
        CHECK(n <= size && n <= limits[i] && n <= CF_VARINT_MAX);
        uint8_t again[CF_VARINT_MAX];
        CHECK(cf_varint_put(again, v) == n && !memcmp(again, data, n));
        if (n <= 9)
            CHECK(v >> (7 * n) == 0);
    }
    return 0;
}
