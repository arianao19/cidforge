#include "dagpb.h"

#undef NDEBUG // checks have side effects: never compile them out
#include <assert.h>
#include <stdio.h>
#include <string.h>

static size_t hex(const char *text, uint8_t *out, size_t cap)
{
    size_t len = strlen(text) / 2;
    assert(strlen(text) % 2 == 0 && len <= cap);
    for (size_t i = 0; i < len; i++) {
        unsigned v = 0;
        assert(sscanf(text + 2 * i, "%2x", &v) == 1);
        out[i] = (uint8_t)v;
    }
    return len;
}

// Kubo 0.43.2, `ipfs add --cid-version=1` of gen 1 262145: the root block
// bafybeiakbxiagprelr65u75xrdgxoabj3a2ltpjofqwbfsi2wnlhy2h2bq.
static const char kubo_root[] =
    "122c0a2401551220d4bb6f759e4f728764dcf26e88d5b5a6f9bd5684fbdc837f97b0"
    "5334983e9a5e120018808010122a0a240155122049994461d6b46390f014c8c5275a"
    "8591ef8764760afe2739cee23f6fbe285778120018010a0c08021881801020808010"
    "2001";

static void test_kubo_root(void)
{
    uint8_t block[256], again[256];
    size_t len = hex(kubo_root, block, sizeof block);
    cf_cid cid, want;
    cf_cid_of(&cid, CF_DAG_PB, block, len);
    assert(!cf_cid_parse(&want, "bafybeiakbxiagprelr65u75xrdgxoabj3a2ltpjofqwbfsi2wnlhy2h2bq"));
    assert(cf_cid_equal(&cid, &want));

    cf_pbnode n;
    assert(!cf_pb_decode(&n, block, len));
    assert(n.nlinks == 2 && n.has_data && n.data_len == 12);
    cf_pblink links[2];
    size_t at = 0;
    assert(cf_pb_link(&n, &at, &links[0]) && cf_pb_link(&n, &at, &links[1]));
    assert(!cf_pb_link(&n, &at, &links[1]) && at == n.links_len);
    assert(links[0].cid.codec == CF_RAW && links[0].has_name &&
           !links[0].name_len && links[0].tsize == 262144);
    assert(links[1].tsize == 1);

    cf_unixfs u;
    assert(!cf_unixfs_decode(&u, n.data, n.data_len));
    assert(u.type == CF_UFS_FILE && u.has_filesize && u.filesize == 262145);
    assert(!u.data_len && u.nsizes == 2);
    uint64_t sizes[2];
    at = 0;
    assert(cf_unixfs_size(&u, &at, &sizes[0]) && sizes[0] == 262144);
    assert(cf_unixfs_size(&u, &at, &sizes[1]) && sizes[1] == 1);
    assert(!cf_unixfs_size(&u, &at, &sizes[1]));

    // The encoders give back Kubo's bytes.
    uint8_t ufs[64];
    size_t ulen = cf_unixfs_file(ufs, sizeof ufs, 262145, sizes, 2);
    assert(ulen == n.data_len && !memcmp(ufs, n.data, ulen));
    assert(cf_pb_encode(again, sizeof again, links, 2, ufs, ulen, true) == len);
    assert(!memcmp(again, block, len));
    for (size_t cap = 0; cap < len; cap++) // too small: nothing, not a part
        assert(!cf_pb_encode(again, cap, links, 2, ufs, ulen, true));
    assert(!cf_unixfs_file(ufs, ulen - 1, 262145, sizes, 2));
}

static void test_other_nodes(void)
{
    uint8_t b[64];
    cf_pbnode n;
    cf_unixfs u;
    // Kubo `ipfs add` (CIDv0) of gen 1 3: a dag-pb leaf holding the bytes.
    size_t len = hex("0a09080212035d6bb41803", b, sizeof b);
    assert(!cf_pb_decode(&n, b, len) && !n.nlinks && n.has_data);
    assert(!cf_unixfs_decode(&u, n.data, n.data_len));
    assert(u.type == CF_UFS_FILE && u.data_len == 3 && u.data[0] == 0x5d &&
           u.filesize == 3 && !u.nsizes);
    // The empty directory, and a node of nothing at all.
    len = hex("0a020801", b, sizeof b);
    assert(!cf_pb_decode(&n, b, len));
    assert(!cf_unixfs_decode(&u, n.data, n.data_len) &&
           u.type == CF_UFS_DIRECTORY);
    assert(!cf_pb_decode(&n, b, 0) && !n.nlinks && !n.has_data);
    // Data present but empty differs from no Data.
    len = hex("0a00", b, sizeof b);
    assert(!cf_pb_decode(&n, b, len) && n.has_data && !n.data_len);
    // A link with no Name and no Tsize, to a CIDv0, round trips as is.
    len = hex("12240a2212205891b5b522d5df086d0ff0b110fbd9d21bb4fc7163af34d08286a2e"
              "846f6be03", b, sizeof b);
    assert(!cf_pb_decode(&n, b, len) && n.nlinks == 1);
    cf_pblink l;
    size_t at = 0;
    assert(cf_pb_link(&n, &at, &l) && l.cid.version == 0 && !l.has_name &&
           !l.has_tsize);
    uint8_t again[64];
    assert(cf_pb_encode(again, sizeof again, &l, 1, NULL, 0, false) == len);
    assert(!memcmp(again, b, len));
    // mode (7) and mtime (8) are skipped.
    len = hex("0802180338a40342020801", b, sizeof b);
    assert(!cf_unixfs_decode(&u, b, len) && u.filesize == 3);
}

static void expect_pb(const char *text, int want)
{
    uint8_t b[128];
    size_t len = hex(text, b, sizeof b);
    cf_pbnode n;
    int got = cf_pb_decode(&n, b, len);
    if (got != want)
        fprintf(stderr, "pb %s: got %d, want %d\n", text, got, want);
    assert(got == want);
}

static void expect_ufs(const char *text, int want)
{
    uint8_t b[128];
    size_t len = hex(text, b, sizeof b);
    cf_unixfs u;
    int got = cf_unixfs_decode(&u, b, len);
    if (got != want)
        fprintf(stderr, "unixfs %s: got %d, want %d\n", text, got, want);
    assert(got == want);
}

#define H "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

static void test_strict(void)
{
    expect_pb("12260a2401551220" H, CF_OK);
    expect_pb("12260a2401551220" H "0a00", CF_OK);
    expect_pb("0a0012260a2401551220" H, CF_E_PB);  // Data before Links
    expect_pb("0a000a00", CF_E_PB);                // two Data
    expect_pb("1a00", CF_E_PB);                    // field 3
    expect_pb("1000", CF_E_PB);                    // Links as a varint
    expect_pb("0800", CF_E_PB);                    // Data as a varint
    expect_pb("0200", CF_E_PB);                    // field 0
    expect_pb("0a", CF_E_PB);                      // no length
    expect_pb("0a01", CF_E_PB);                    // length past the end
    expect_pb("0a8000", CF_E_PB);                  // length not minimal
    expect_pb("0affffffffffffffffff01", CF_E_PB);  // length 2^64 - 1
    expect_pb("8a0000", CF_E_PB);                  // key not minimal
    expect_pb("12021200", CF_E_PB);                // link without Hash
    expect_pb("122a0a2401551220" H "12001800", CF_OK);
    expect_pb("122a1200" "0a2401551220" H "1800", CF_E_PB); // Name first
    expect_pb("122a0a2401551220" H "18001800", CF_E_PB);    // Tsize twice
    expect_pb("122a0a2401551220" H "18002200", CF_E_PB);    // field 4
    expect_pb("12280a2401551220" H "1a00", CF_E_PB);        // Tsize as bytes
    expect_pb("12260a2401711220" H, CF_E_CODEC);            // dag-cbor child
    expect_pb("12260a2401551320" H, CF_E_HASH);
    expect_pb("12250a2301551220" H, CF_E_PB);               // short CID
    expect_pb("12260a2402551220" H, CF_E_VERSION);
    // Links sorted by Name bytes; no Name sorts as the empty one.
#define L(n) "12290a2401551220" H "1201" n
    expect_pb(L("61") L("7a"), CF_OK);
    expect_pb(L("7a") L("61"), CF_E_PB);
    expect_pb(L("61") L("61"), CF_OK);
    expect_pb("12280a2401551220" H "1200" L("61"), CF_OK);
    expect_pb(L("61") "12260a2401551220" H, CF_E_PB);
    expect_pb("122a0a2401551220" H "12026161" L("61"), CF_E_PB); // "aa", "a"
#undef L
    cf_pblink two[2];
    memset(two, 0, sizeof two);
    uint8_t out[256];
    two[0].name = (const uint8_t *)"z";
    two[1].name = (const uint8_t *)"a";
    two[0].name_len = two[1].name_len = 1;
    two[0].has_name = two[1].has_name = true;
    assert(!cf_cid_parse(&two[0].cid, "bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku"));
    two[1].cid = two[0].cid;
    assert(!cf_pb_encode(out, sizeof out, two, 2, NULL, 0, false));
    two[0].name = (const uint8_t *)"a";
    assert(cf_pb_encode(out, sizeof out, two, 2, NULL, 0, false));

    expect_ufs("0802", CF_OK);
    expect_ufs("", CF_E_UNIXFS);              // no Type
    expect_ufs("0806", CF_E_UNIXFS);          // Type 6
    expect_ufs("1201aa", CF_E_UNIXFS);        // Data without Type
    expect_ufs("08020802", CF_E_UNIXFS);      // Type twice
    expect_ufs("0802180118012001", CF_E_UNIXFS); // filesize twice
    expect_ufs("18010802", CF_E_UNIXFS);      // fields descending
    expect_ufs("080220011801", CF_E_UNIXFS);  // blocksizes before filesize
    expect_ufs("0802200120022003", CF_OK);
    expect_ufs("0802220100", CF_E_UNIXFS);    // packed blocksizes
    expect_ufs("08021a00", CF_E_UNIXFS);      // filesize as bytes
    expect_ufs("08024800", CF_E_UNIXFS);      // field 9
    expect_ufs("080218", CF_E_UNIXFS);        // truncated
    expect_ufs("08024201", CF_E_UNIXFS);      // mtime past the end
    expect_ufs("080238ffffffff0f", CF_OK);    // mode 2^32 - 1
    expect_ufs("0802388080808010", CF_E_UNIXFS); // mode 2^32
    expect_ufs("08024201ff", CF_E_UNIXFS);    // mtime not a UnixTime
    expect_ufs("080242020801", CF_OK);        // mtime: Seconds
    expect_ufs("080242070801" "1501000000", CF_OK); // and nanoseconds
    expect_ufs("080242070801" "15ffc99a3b", CF_OK); // 1e9 - 1
    expect_ufs("080242070801" "1500ca9a3b", CF_E_UNIXFS); // 1e9
    expect_ufs("080242070801" "1500000000", CF_E_UNIXFS); // 0
    expect_ufs("0802420515" "01000000", CF_E_UNIXFS); // no Seconds
    expect_ufs("0802420408010801", CF_E_UNIXFS); // Seconds twice
    expect_ufs("08024205" "0d01000000", CF_E_UNIXFS); // Seconds as fixed32
    expect_ufs("080242060801" "15010000", CF_E_UNIXFS); // short fixed32
}

int main(void)
{
    test_kubo_root();
    test_other_nodes();
    test_strict();
    puts("test_dagpb: ok");
    return 0;
}
