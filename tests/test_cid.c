#include "cid.h"
#include "sha256.h"

#undef NDEBUG // checks have side effects: never compile them out
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void hex(const char *text, uint8_t *out, size_t len)
{
    assert(strlen(text) == 2 * len);
    for (size_t i = 0; i < len; i++) {
        unsigned v = 0;
        assert(sscanf(text + 2 * i, "%2x", &v) == 1);
        out[i] = (uint8_t)v;
    }
}

static void expect_sha(const void *data, size_t len, const char *want)
{
    uint8_t got[32], bytes[32];
    cf_sha256(data, len, got);
    hex(want, bytes, 32);
    assert(!memcmp(got, bytes, 32));
}

static void test_sha256(void)
{
    // FIPS 180-2 appendix B and the NIST CAVP short-message examples.
    expect_sha("", 0, "e3b0c44298fc1c149afbf4c8996fb924"
                      "27ae41e4649b934ca495991b7852b855");
    expect_sha("abc", 3, "ba7816bf8f01cfea414140de5dae2223"
                         "b00361a396177a9cb410ff61f20015ad");
    const char *m448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    expect_sha(m448, strlen(m448), "248d6a61d20638b8e5c026930c3e6039"
                                   "a33ce45964ff2167f6ecedd419db06c1");
    const char *m896 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
                       "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
    expect_sha(m896, strlen(m896), "cf5b16a778af8380036ce59e7b049237"
                                   "0b249b11e8f07a51afac45037afee9d1");
    uint8_t *million = malloc(1000000);
    assert(million);
    memset(million, 'a', 1000000);
    expect_sha(million, 1000000, "cdc76e5c9914fb9281a1c7e284d73e67"
                                 "f1809a48a497200e046d39ccc7112cd0");
    free(million);
    // Every length 0..199 (all padding boundaries: 55, 56, 63, 64, ...),
    // then the hash of the concatenated digests (Python hashlib).
    static uint8_t many[200], chain[200 * 32];
    for (unsigned n = 0; n < 200; n++) {
        for (unsigned i = 0; i < n; i++)
            many[i] = (uint8_t)(i * 7 + n);
        cf_sha256(many, n, chain + 32 * n);
    }
    expect_sha(chain, sizeof chain, "8c7c9ff69da76fc28823a1cb97268672"
                                    "663e628e1ea955868b16db46bab0545d");
}

static void expect_varint(uint64_t v, const char *want)
{
    uint8_t out[CF_VARINT_MAX], bytes[CF_VARINT_MAX];
    size_t n = cf_varint_put(out, v);
    assert(n == strlen(want) / 2);
    hex(want, bytes, n);
    assert(!memcmp(out, bytes, n));
    uint64_t back;
    assert(cf_varint_get(out, n, CF_VARINT_MAX, &back) == n && back == v);
    assert(!cf_varint_get(out, n - 1, CF_VARINT_MAX, &back)); // truncated
}

static void expect_bad_varint(const char *text, size_t max)
{
    uint8_t bytes[16];
    size_t len = strlen(text) / 2;
    hex(text, bytes, len);
    uint64_t v;
    assert(!cf_varint_get(bytes, len, max, &v));
}

static void test_varint(void)
{
    expect_varint(0, "00");
    expect_varint(1, "01");
    expect_varint(127, "7f");
    expect_varint(128, "8001");
    expect_varint(300, "ac02");
    expect_varint(16384, "808001");
    expect_varint(UINT64_C(0x7fffffffffffffff), "ffffffffffffffff7f");
    expect_varint(UINT64_MAX, "ffffffffffffffffff01");
    expect_bad_varint("8000", 9);   // 0 in two bytes
    expect_bad_varint("ff00", 9);   // 127 in two bytes
    expect_bad_varint("80", 9);     // no last byte
    expect_bad_varint("", 9);
    expect_bad_varint("ffffffffffffffff8001", 9);   // 2^63: over 9 bytes
    expect_bad_varint("ffffffffffffffffff02", 10);  // over 64 bits
    expect_bad_varint("ffffffffffffffffff8001", 16); // 11 bytes
    uint8_t one[2] = {0x05, 0xff};
    uint64_t v;
    assert(cf_varint_get(one, 2, 9, &v) == 1 && v == 5); // stops at its end
}

static void expect_parse(const char *text, int want)
{
    cf_cid cid;
    int got = cf_cid_parse(&cid, text);
    if (got != want)
        fprintf(stderr, "%s: got %d, want %d\n", text, got, want);
    assert(got == want);
}

static void expect_bytes(const char *text, int want)
{
    uint8_t bytes[64];
    size_t len = strlen(text) / 2;
    hex(text, bytes, len);
    cf_cid cid;
    int got = cf_cid_get(&cid, bytes, len);
    if (got != want)
        fprintf(stderr, "%s: got %d, want %d\n", text, got, want);
    assert(got == want);
}

static void test_cid(void)
{
    // Kubo: `ipfs add --cid-version=1` of an empty file.
    cf_cid cid, back;
    char text[CF_CID_STR_MAX];
    assert(!cf_cid_parse(&cid, "bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku"));
    cf_cid_of(&back, CF_RAW, "", 0);
    assert(cid.version == 1 && cid.codec == CF_RAW && cf_cid_equal(&cid, &back));
    cf_cid_format(&back, text);
    assert(!strcmp(text, "bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku"));

    // The empty UnixFS directory: CIDv0 and its CIDv1 (Kubo, go-cid).
    static const uint8_t empty_dir[] = {0x0a, 0x02, 0x08, 0x01};
    assert(!cf_cid_parse(&cid, "QmUNLLsPACCz1vLxQVkXqqLX5R1X345qqfHbsf67hvA3Nn"));
    assert(cid.version == 0 && cid.codec == CF_DAG_PB);
    cf_cid_of(&back, CF_DAG_PB, empty_dir, sizeof empty_dir);
    assert(cf_cid_equal(&cid, &back));
    cf_cid_format(&cid, text);
    assert(!strcmp(text, "bafybeiczsscdsbs7ffqz55asqdf3smv6klcw3gofszvwlyarci47bgf354"));
    uint8_t bin[CF_CID_BIN_MAX];
    assert(cf_cid_put(&cid, bin) == 34 && bin[0] == 0x12 && bin[1] == 0x20);
    assert(!cf_cid_get(&back, bin, 34) && back.version == 0);
    back.version = 1;
    assert(cf_cid_put(&back, bin) == 36 && bin[0] == 1 && bin[1] == 0x70);

    // Kubo 0.43.2: `ipfs add` (CIDv0) of gen 1 3, and its block.
    uint8_t leaf[11];
    hex("0a09080212035d6bb41803", leaf, sizeof leaf);
    assert(!cf_cid_parse(&cid, "QmVkrjoC6GKcyTTjtnVsCshp8VF9KHHzW71RtwVD2E3sxt"));
    cf_cid_of(&back, CF_DAG_PB, leaf, sizeof leaf);
    assert(cf_cid_equal(&cid, &back));

    expect_parse("", CF_E_MULTIBASE);
    expect_parse("b", CF_E_MULTIBASE);
    expect_parse("BAFKREIHDWDCEFGH4DQKJV67UZCMW7OJEE6XEDZDETOJUZJEVTENXQUVYKU",
                 CF_E_MULTIBASE); // base32 upper is another multibase
    expect_parse("zb2rhe5P4gXftAwvA4eXQ5HJwsER2owDyS9sKaQRRVQPn93bA",
                 CF_E_MULTIBASE); // base58btc CIDv1
    expect_parse("f01551220e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                 CF_E_MULTIBASE);
    expect_parse("bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvykv",
                 CF_E_CID); // trailing bits not zero
    expect_parse("bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyk",
                 CF_E_CID); // one character short
    expect_parse("bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvy",
                 CF_E_CID); // two short: a byte short
    expect_parse("bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyk1",
                 CF_E_CID); // '1' is not base32
    expect_parse("bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku=",
                 CF_E_CID); // no padding
    expect_parse("bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvykuaaaaaa",
                 CF_E_CID); // too long
    expect_parse("QmUNLLsPACCz1vLxQVkXqqLX5R1X345qqfHbsf67hvA3N", CF_E_CID);
    expect_parse("QmUNLLsPACCz1vLxQVkXqqLX5R1X345qqfHbsf67hvA3N0", CF_E_CID);
    expect_parse("QmUNLLsPACCz1vLxQVkXqqLX5R1X345qqfHbsf67hvA3NI", CF_E_CID);
    // The CIDv0 bytes under base32: CIDv0 has no multibase form.
    expect_parse("bciqftfeehedf6klbt32bfaglxezl4uwfnwm4lftlmxqbcerz6cmlx3y", CF_E_VERSION);

    char hash[65];
    for (int i = 0; i < 64; i++)
        hash[i] = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"[i];
    hash[64] = 0;
    char buf[160];
    snprintf(buf, sizeof buf, "01551220%s", hash);
    expect_bytes(buf, CF_OK);
    snprintf(buf, sizeof buf, "01701220%s", hash);
    expect_bytes(buf, CF_OK);
    snprintf(buf, sizeof buf, "01711220%s", hash); // dag-cbor
    expect_bytes(buf, CF_E_CODEC);
    snprintf(buf, sizeof buf, "01b0011220%s", hash); // codec 0xb0 (2 bytes)
    expect_bytes(buf, CF_E_CODEC);
    snprintf(buf, sizeof buf, "01551320%s", hash); // sha2-512 code
    expect_bytes(buf, CF_E_HASH);
    snprintf(buf, sizeof buf, "01551200"); // sha2-256 of length 0
    expect_bytes(buf, CF_E_HASH);
    snprintf(buf, sizeof buf, "01550020%s", hash); // identity
    expect_bytes(buf, CF_E_HASH);
    snprintf(buf, sizeof buf, "02551220%s", hash);
    expect_bytes(buf, CF_E_VERSION);
    snprintf(buf, sizeof buf, "00551220%s", hash);
    expect_bytes(buf, CF_E_VERSION);
    snprintf(buf, sizeof buf, "8100551220%s", hash); // version 1, not minimal
    expect_bytes(buf, CF_E_VARINT);
    snprintf(buf, sizeof buf, "01551220%s00", hash); // trailing byte
    expect_bytes(buf, CF_E_CID);
    snprintf(buf, sizeof buf, "01551220%.62s", hash); // a byte short
    expect_bytes(buf, CF_E_CID);
    snprintf(buf, sizeof buf, "1220%.62s", hash); // CIDv0 a byte short
    expect_bytes(buf, CF_E_HASH);
    expect_bytes("", CF_E_VARINT);
    expect_bytes("0155", CF_E_VARINT);

    // Round trips over many digests, both codecs, both versions.
    for (unsigned i = 0; i < 2000; i++) {
        uint8_t data[4] = {(uint8_t)i, (uint8_t)(i >> 8), 1, 2};
        cf_cid_of(&cid, i & 1 ? CF_RAW : CF_DAG_PB, data, sizeof data);
        if (i % 3 == 0 && cid.codec == CF_DAG_PB)
            cid.version = 0;
        cf_cid_format(&cid, text);
        assert(strlen(text) == 59 && text[0] == 'b');
        assert(!cf_cid_parse(&back, text) && cf_cid_equal(&back, &cid));
        assert(back.version == 1);
        size_t n = cf_cid_put(&cid, bin);
        assert(!cf_cid_get(&back, bin, n) && cf_cid_equal(&back, &cid) &&
               back.version == cid.version);
    }
}

// A cf_cid built by hand with a codec cidforge does not support: nothing
// may write past CF_CID_BIN_MAX or CF_CID_STR_MAX, everything refuses it.
static void test_invalid_struct(void)
{
    cf_cid cid;
    assert(cf_cid_of(&cid, 0x80, "", 0) == CF_E_CODEC); // two-byte codec
    assert(cf_cid_of(&cid, 0x71, "", 0) == CF_E_CODEC);
    assert(cf_cid_of(&cid, CF_RAW, "", 0) == CF_OK && cf_cid_valid(&cid));
    cid.codec = 0x80;
    assert(!cf_cid_valid(&cid));
    uint8_t bin[CF_CID_BIN_MAX];
    char text[CF_CID_STR_MAX];
    assert(cf_cid_put(&cid, bin) == 0);
    cf_cid_format(&cid, text);
    assert(!strcmp(text, ""));
    cid.codec = CF_RAW;
    cid.version = 0; // CIDv0 is dag-pb only
    assert(!cf_cid_valid(&cid) && cf_cid_put(&cid, bin) == 0);
    cid.version = 2;
    assert(!cf_cid_valid(&cid));
}

int main(void)
{
    test_sha256();
    test_varint();
    test_cid();
    test_invalid_struct();
    puts("test_cid: ok");
    return 0;
}
