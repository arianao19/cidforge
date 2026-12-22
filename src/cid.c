#include "cid.h"
#include "sha256.h"

#include <string.h>

const char *cf_strerror(int err)
{
    switch (err) {
    case CF_OK: return "no error";
    case CF_E_IO: return "input/output error";
    case CF_E_NOMEM: return "out of memory";
    case CF_E_NOTFOUND: return "block not in the store";
    case CF_E_CORRUPT: return "block does not match its CID";
    case CF_E_TOOBIG: return "over a size limit";
    case CF_E_VARINT: return "bad varint";
    case CF_E_MULTIBASE: return "unsupported multibase (want base32 'b' or CIDv0 'Qm')";
    case CF_E_CID: return "malformed CID";
    case CF_E_VERSION: return "unsupported CID version";
    case CF_E_CODEC: return "unsupported codec (want raw or dag-pb)";
    case CF_E_HASH: return "unsupported multihash (want sha2-256)";
    case CF_E_PB: return "malformed dag-pb node";
    case CF_E_UNIXFS: return "malformed UnixFS data";
    case CF_E_NOTFILE: return "not a UnixFS file";
    case CF_E_DAG: return "DAG sizes disagree";
    case CF_E_DEPTH: return "DAG too deep";
    case CF_E_STORE: return "not a cidforge store, or an unexpected file in one";
    case CF_E_HTTP: return "bad HTTP response";
    case CF_E_NET: return "network error";
    default: return "unknown error";
    }
}

size_t cf_varint_put(uint8_t *out, uint64_t v)
{
    size_t n = 0;
    while (v >= 0x80) {
        out[n++] = (uint8_t)(v | 0x80);
        v >>= 7;
    }
    out[n++] = (uint8_t)v;
    return n;
}

size_t cf_varint_get(const uint8_t *p, size_t len, size_t max, uint64_t *v)
{
    uint64_t x = 0;
    for (size_t i = 0; i < len && i < max && i < CF_VARINT_MAX; i++) {
        if (i == 9 && p[i] > 1)
            return 0; // past bit 63
        x |= (uint64_t)(p[i] & 0x7f) << (7 * i);
        if (!(p[i] & 0x80)) {
            if (i && !p[i])
                return 0; // a zero top group: not minimal
            *v = x;
            return i + 1;
        }
    }
    return 0;
}

bool cf_cid_valid(const cf_cid *cid)
{
    return (cid->version == 1 &&
            (cid->codec == CF_RAW || cid->codec == CF_DAG_PB)) ||
           (cid->version == 0 && cid->codec == CF_DAG_PB);
}

int cf_cid_of(cf_cid *cid, unsigned codec, const void *data, size_t len)
{
    memset(cid, 0, sizeof *cid); // invalid until the end
    if (codec != CF_RAW && codec != CF_DAG_PB)
        return CF_E_CODEC;
    cf_sha256(data, len, cid->digest);
    cid->version = 1;
    cid->codec = codec;
    return CF_OK;
}

bool cf_cid_equal(const cf_cid *a, const cf_cid *b)
{
    // The version is only an encoding: v0 and v1 dag-pb name the same block.
    return a->codec == b->codec && !memcmp(a->digest, b->digest, CF_DIGEST);
}

size_t cf_cid_put(const cf_cid *cid, uint8_t out[CF_CID_BIN_MAX])
{
    size_t n = 0;
    if (!cf_cid_valid(cid))
        return 0; // a codec past 0x7f would not fit
    if (cid->version)
        n += cf_varint_put(out + n, 1);
    if (cid->version)
        n += cf_varint_put(out + n, cid->codec);
    n += cf_varint_put(out + n, CF_SHA2_256);
    n += cf_varint_put(out + n, CF_DIGEST);
    memcpy(out + n, cid->digest, CF_DIGEST);
    return n + CF_DIGEST;
}

int cf_cid_get(cf_cid *cid, const uint8_t *p, size_t len)
{
    if (len && p[0] == CF_SHA2_256) { // CIDv0: a bare sha2-256 multihash
        if (len != 2 + CF_DIGEST || p[1] != CF_DIGEST)
            return CF_E_HASH;
        cid->version = 0;
        cid->codec = CF_DAG_PB;
        memcpy(cid->digest, p + 2, CF_DIGEST);
        return CF_OK;
    }
    uint64_t version, codec, hash, size;
    size_t at = 0, n;
    if (!(n = cf_varint_get(p, len, 9, &version)))
        return CF_E_VARINT;
    if (version != 1)
        return CF_E_VERSION;
    at += n;
    if (!(n = cf_varint_get(p + at, len - at, 9, &codec)))
        return CF_E_VARINT;
    if (codec != CF_RAW && codec != CF_DAG_PB)
        return CF_E_CODEC;
    at += n;
    if (!(n = cf_varint_get(p + at, len - at, 9, &hash)))
        return CF_E_VARINT;
    at += n;
    if (hash != CF_SHA2_256)
        return CF_E_HASH;
    if (!(n = cf_varint_get(p + at, len - at, 9, &size)))
        return CF_E_VARINT;
    at += n;
    if (size != CF_DIGEST)
        return CF_E_HASH;
    if (len - at != CF_DIGEST)
        return CF_E_CID;
    cid->version = 1;
    cid->codec = (unsigned)codec;
    memcpy(cid->digest, p + at, CF_DIGEST);
    return CF_OK;
}

static const char b32[] = "abcdefghijklmnopqrstuvwxyz234567";
static const char b58[] =
    "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";

static int digit(const char *alphabet, char c)
{
    const char *at = c ? strchr(alphabet, c) : NULL;
    return at ? (int)(at - alphabet) : -1;
}

// RFC 4648 base32 without padding. Unused trailing bits must be zero and a
// length that leaves 5 or more of them is refused: one text per value.
static size_t base32_decode(const char *s, size_t len, uint8_t *out, size_t cap)
{
    uint32_t acc = 0;
    unsigned bits = 0;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        int d = digit(b32, s[i]);
        if (d < 0)
            return 0;
        acc = (acc << 5 | (uint32_t)d) & 0xfff; // at most 12 bits matter
        bits += 5;
        if (bits >= 8) {
            if (n == cap)
                return 0;
            bits -= 8;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    if (bits >= 5 || (acc & ((1u << bits) - 1)))
        return 0;
    return n;
}

// CIDv0 text is always 46 characters; 34 bytes starting 0x12 0x20 always
// need exactly 46 digits, so each such multihash has one text.
static int base58_cidv0(const char *s, size_t len, uint8_t out[2 + CF_DIGEST])
{
    if (len != 46)
        return CF_E_CID;
    memset(out, 0, 2 + CF_DIGEST);
    for (size_t i = 0; i < len; i++) {
        int d = digit(b58, s[i]);
        if (d < 0)
            return CF_E_CID;
        unsigned carry = (unsigned)d;
        for (size_t j = 2 + CF_DIGEST; j-- > 0;) {
            carry += 58u * out[j];
            out[j] = (uint8_t)carry;
            carry >>= 8;
        }
        if (carry)
            return CF_E_CID; // over 34 bytes
    }
    return CF_OK;
}

int cf_cid_parse(cf_cid *cid, const char *text)
{
    size_t len = 0;
    while (len < CF_CID_STR_MAX && text[len])
        len++;
    bool v0 = text[0] == 'Q' && text[1] == 'm';
    if (!v0 && (text[0] != 'b' || len < 2))
        return CF_E_MULTIBASE;
    if (len == CF_CID_STR_MAX)
        return CF_E_CID;
    uint8_t bytes[CF_CID_STR_MAX];
    if (v0) {
        int err = base58_cidv0(text, len, bytes);
        return err ? err : cf_cid_get(cid, bytes, 2 + CF_DIGEST);
    }
    size_t n = base32_decode(text + 1, len - 1, bytes, sizeof bytes);
    if (!n)
        return CF_E_CID;
    int err = cf_cid_get(cid, bytes, n);
    if (!err && cid->version != 1)
        return CF_E_VERSION; // CIDv0 has no multibase form
    return err;
}

void cf_cid_format(const cf_cid *cid, char out[CF_CID_STR_MAX])
{
    cf_cid v1 = *cid;
    v1.version = 1;
    uint8_t bytes[CF_CID_BIN_MAX];
    size_t len = cf_cid_put(&v1, bytes), n = 0;
    uint32_t acc = 0;
    unsigned bits = 0;
    out[0] = 0;
    if (!len)
        return;
    out[n++] = 'b';
    for (size_t i = 0; i < len; i++) {
        acc = (acc << 8 | bytes[i]) & 0xfff;
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out[n++] = b32[(acc >> bits) & 31];
        }
    }
    if (bits)
        out[n++] = b32[(acc << (5 - bits)) & 31];
    out[n] = 0;
}
