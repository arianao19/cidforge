// Response heads: CF_OK or CF_E_HTTP with a reason, a head that ends in
// CRLF CRLF within the limit, and the same answer from the head alone as
// from it with the body after it.

#include "../http.h"
#include "fuzz.h"

#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const char *p = (const char *)data;
    cf_http_resp r, again;
    size_t used, used2;
    int err = cf_http_response(&r, p, size, &used);
    if (err) {
        CHECK(err == CF_E_HTTP && r.why && !used);
        return 0;
    }
    if (!used) {
        CHECK(size < CF_HTTP_HEAD_MAX);
        return 0;
    }
    CHECK(used >= 4 && used <= size && used <= CF_HTTP_HEAD_MAX);
    CHECK(!memcmp(p + used - 4, "\r\n\r\n", 4));
    CHECK(r.status >= 100 && r.status <= 599);
    CHECK(r.has_length || !r.length);
    CHECK(!cf_http_response(&again, p, used, &used2) && used2 == used);
    CHECK(again.status == r.status && again.has_length == r.has_length &&
          again.length == r.length && again.coded == r.coded &&
          again.raw == r.raw && again.keep == r.keep);
    return 0;
}
