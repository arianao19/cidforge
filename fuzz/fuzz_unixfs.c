// UnixFS Data messages: the fields kept (Type, Data, filesize, blocksizes)
// come first in ascending order, so written back they are a prefix of the
// input; the skipped fields follow them.

#include "../dagpb.h"
#include "fuzz.h"

#include <string.h>

static size_t put(uint8_t *out, size_t at, uint64_t key, uint64_t v)
{
    at += cf_varint_put(out + at, key);
    return at + cf_varint_put(out + at, v);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    cf_unixfs u;
    int err = cf_unixfs_decode(&u, data, size);
    CHECK(err >= CF_OK && err <= CF_E_NET);
    if (err)
        return 0;
    CHECK(u.type <= CF_UFS_HAMT);
    CHECK(!u.data || (u.data >= data && u.data_len <= size &&
                      (size_t)(u.data - data) <= size - u.data_len));
    CHECK(!u.nsizes || (u.sizes >= data && u.sizes_len <= size &&
                        (size_t)(u.sizes - data) <= size - u.sizes_len));
    // Slack for one field past size, so a broken check fails before an
    // overrun of this buffer.
    uint8_t *again = malloc(size + 4 * CF_VARINT_MAX);
    if (!again)
        abort();
    size_t len = put(again, 0, 1 << 3 | 0, u.type);
    if (u.data) {
        len += cf_varint_put(again + len, 2 << 3 | 2);
        len += cf_varint_put(again + len, u.data_len);
        CHECK(len + u.data_len <= size);
        memcpy(again + len, u.data, u.data_len);
        len += u.data_len;
    }
    CHECK(len <= size);
    if (u.has_filesize)
        len = put(again, len, 3 << 3 | 0, u.filesize);
    size_t at = 0, count = 0;
    uint64_t v;
    while (cf_unixfs_size(&u, &at, &v)) {
        CHECK(len <= size);
        len = put(again, len, 4 << 3 | 0, v);
        count++;
    }
    CHECK(count == u.nsizes && at == u.sizes_len);
    CHECK(len <= size && !memcmp(again, data, len));
    free(again);
    return 0;
}
