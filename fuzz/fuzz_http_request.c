// Request heads: a known status, a head that ends in CRLF CRLF within the
// limit, and the same answer from the head alone as from it with more bytes
// after it.

#include "../http.h"
#include "fuzz.h"

#include <string.h>

static bool same(const cf_http_req *a, const cf_http_req *b)
{
    return a->head == b->head && a->probe == b->probe &&
           a->keep == b->keep && a->not_modified == b->not_modified &&
           a->only_if_cached == b->only_if_cached &&
           (a->probe || (a->cid.version == b->cid.version &&
                         cf_cid_equal(&a->cid, &b->cid)));
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *p = (const char *)data;
    cf_http_req r, again;
    size_t used, used2;
    int status = cf_http_request(&r, p, size, &used);
    switch (status) {
    case 0:
        CHECK(size < CF_HTTP_HEAD_MAX && !used);
        return 0;
    case 200:
        break;
    case 400: case 404: case 405: case 406: case 414: case 431: case 505:
        CHECK(!used);
        return 0;
    default:
        CHECK(!"unknown status");
    }
    CHECK(used >= 4 && used <= size && used <= CF_HTTP_HEAD_MAX);
    CHECK(!memcmp(p + used - 4, "\r\n\r\n", 4));
    CHECK(r.probe || cf_cid_valid(&r.cid));
    CHECK(cf_http_request(&again, p, used, &used2) == 200 && used2 == used);
    CHECK(same(&r, &again));
    return 0;
}
