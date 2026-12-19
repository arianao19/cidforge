// CID text, base32 lower and base58btc: one text per CID, so a parsed CID
// formats back to the input, and the text it formats to parses to it.

#include "../cid.h"
#include "fuzz.h"

#include <string.h>

// base58btc of the 34-byte multihash, for the CIDv0 check.
static void base58(const uint8_t *p, size_t len, char *out, size_t cap)
{
    static const char b58[] =
        "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
    uint8_t digits[64] = {0}; // little-endian base 58
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned carry = p[i];
        for (size_t j = 0; j < n; j++) {
            carry += 256u * digits[j];
            digits[j] = (uint8_t)(carry % 58);
            carry /= 58;
        }
        while (carry) {
            CHECK(n < sizeof digits);
            digits[n++] = (uint8_t)(carry % 58);
            carry /= 58;
        }
    }
    size_t k = 0;
    for (size_t i = 0; i < len && !p[i]; i++)
        out[k++] = '1';
    while (n)
        out[k++] = b58[digits[--n]];
    CHECK(k < cap);
    out[k] = 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    char *text = malloc(size + 1);
    if (!text)
        return 0;
    memcpy(text, data, size);
    text[size] = 0;
    cf_cid cid, back;
    int err = cf_cid_parse(&cid, text);
    CHECK(err >= CF_OK && err <= CF_E_NET);
    if (!err) {
        CHECK(cf_cid_valid(&cid));
        char again[CF_CID_STR_MAX];
        if (cid.version == 0) {
            uint8_t bin[CF_CID_BIN_MAX];
            size_t n = cf_cid_put(&cid, bin);
            CHECK(n == 2 + CF_DIGEST);
            base58(bin, n, again, sizeof again);
            CHECK(!strcmp(again, text));
        }
        cf_cid_format(&cid, again);
        if (cid.version == 1)
            CHECK(!strcmp(again, text));
        CHECK(!cf_cid_parse(&back, again));
        CHECK(back.version == 1 && cf_cid_equal(&cid, &back));
    }
    free(text);
    return 0;
}
