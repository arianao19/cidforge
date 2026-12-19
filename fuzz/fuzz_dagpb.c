// dag-pb nodes: only the canonical form decodes, so a decoded node encodes
// back to the input, and every link and the data lie inside it.

#include "../dagpb.h"
#include "fuzz.h"

#include <string.h>

static bool inside(const uint8_t *p, size_t len, const uint8_t *in,
                   size_t in_len)
{
    return !len || (p >= in && len <= in_len && p - in <= (ptrdiff_t)(in_len - len));
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    cf_pbnode n;
    int err = cf_pb_decode(&n, data, size);
    CHECK(err >= CF_OK && err <= CF_E_NET);
    if (err)
        return 0;
    CHECK(inside(n.links, n.links_len, data, size));
    CHECK(!n.has_data || inside(n.data, n.data_len, data, size));
    cf_pblink *links = malloc((n.nlinks ? n.nlinks : 1) * sizeof *links);
    uint8_t *again = malloc(size ? size : 1);
    if (!links || !again)
        abort();
    size_t at = 0, count = 0;
    while (count <= n.nlinks && cf_pb_link(&n, &at, &links[count])) {
        CHECK(cf_cid_valid(&links[count].cid));
        CHECK(inside(links[count].name, links[count].name_len, data, size));
        if (++count == n.nlinks)
            break;
    }
    CHECK(count == n.nlinks && at == n.links_len);
    cf_pblink extra;
    CHECK(!cf_pb_link(&n, &at, &extra));
    size_t len = cf_pb_encode(again, size, links, n.nlinks, n.data,
                              n.data_len, n.has_data);
    CHECK(len == size && !memcmp(again, data, size));
    if (size)
        CHECK(!cf_pb_encode(again, size - 1, links, n.nlinks, n.data,
                            n.data_len, n.has_data));
    free(again);
    free(links);
    return 0;
}
