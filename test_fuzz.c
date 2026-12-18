#define _POSIX_C_SOURCE 200809L
#include "dag.h"
#include "dagpb.h"
#include "import.h"
#include "store.h"

#undef NDEBUG // checks have side effects: never compile them out
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#ifdef _WIN32
#include "os.h"
#else
#include <dirent.h>
#include <unistd.h>
#endif

// Fuzzes every decoder that takes bytes from disk or the command line, with
// the standard library only. Inputs are valid samples damaged byte-wise,
// plus random bytes. Each input sits in a buffer of its exact size, so an
// over-read shows under -fsanitize=address. Whatever a decoder accepts must
// encode back to the same bytes. Then a small DAG is walked with damaged
// nodes stored under their true hashes: hostile content, valid CIDs.
// Usage: test_fuzz [iterations] [seed]

static uint64_t rng = 0x9e3779b97f4a7c15u;

static uint64_t rnd(void) // xorshift64*
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return rng * 0x2545f4914f6cdd1du;
}

static size_t below(size_t n)
{
    return n ? (size_t)(rnd() % n) : 0;
}

enum { CAP = 512 };

// One random edit of p[0..len) in place; returns the new length (<= CAP).
static size_t damage(uint8_t *p, size_t len)
{
    switch (below(7)) {
    case 0: // flip a bit
        if (len)
            p[below(len)] ^= (uint8_t)(1u << below(8));
        return len;
    case 1: // any byte
        if (len)
            p[below(len)] = (uint8_t)rnd();
        return len;
    case 2: // a byte protobuf and varints care about
        if (len) {
            static const uint8_t edge[] = {0x00, 0x01, 0x7f, 0x80, 0xff,
                                           0x0a, 0x12, 0x18, 0x20, 0x22};
            p[below(len)] = edge[below(sizeof edge)];
        }
        return len;
    case 3: // insert
        if (len < CAP) {
            size_t at = below(len + 1);
            memmove(p + at + 1, p + at, len - at);
            p[at] = (uint8_t)rnd();
            return len + 1;
        }
        return len;
    case 4: // delete
        if (len) {
            size_t at = below(len);
            memmove(p + at, p + at + 1, len - at - 1);
            return len - 1;
        }
        return len;
    case 5: // truncate
        return below(len + 1);
    default: { // repeat a slice
        size_t from = below(len + 1), n = below(len - from + 1);
        if (len + n > CAP)
            return len;
        memcpy(p + len, p + from, n);
        return len + n;
    }
    }
}

static size_t hex(const char *text, uint8_t *out)
{
    size_t len = strlen(text) / 2;
    for (size_t i = 0; i < len; i++) {
        unsigned v = 0;
        assert(sscanf(text + 2 * i, "%2x", &v) == 1);
        out[i] = (uint8_t)v;
    }
    return len;
}

static const char *const samples[] = {
    // Kubo root of gen 1 262145, a Kubo CIDv0 leaf, the empty directory.
    "122c0a2401551220d4bb6f759e4f728764dcf26e88d5b5a6f9bd5684fbdc837f97b0"
    "5334983e9a5e120018808010122a0a240155122049994461d6b46390f014c8c5275a"
    "8591ef8764760afe2739cee23f6fbe285778120018010a0c08021881801020808010"
    "2001",
    "0a09080212035d6bb41803",
    "0a020801",
    // UnixFS: inner file node; with mode and mtime.
    "080218818010208080102001",
    "0802180338a40342020801",
    // CIDs: v1 raw, v1 dag-pb, v0.
    "01551220e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
    "01701220e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
    "1220e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
    // A varint.
    "ffffffffffffffffff01",
};

static const char *const texts[] = {
    "bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku",
    "bafybeiakbxiagprelr65u75xrdgxoabj3a2ltpjofqwbfsi2wnlhy2h2bq",
    "QmUNLLsPACCz1vLxQVkXqqLX5R1X345qqfHbsf67hvA3Nn",
};

static void check_bytes(const uint8_t *in, size_t len)
{
    // Exact-size copy: a read past len is a read past the allocation.
    uint8_t *p = malloc(len ? len : 1);
    assert(p);
    memcpy(p, in, len);

    uint64_t v;
    size_t n = cf_varint_get(p, len, CF_VARINT_MAX, &v);
    if (n) {
        uint8_t again[CF_VARINT_MAX];
        assert(cf_varint_put(again, v) == n && !memcmp(again, p, n));
    }

    cf_cid cid;
    if (!cf_cid_get(&cid, p, len)) {
        uint8_t again[CF_CID_BIN_MAX];
        assert(cf_cid_put(&cid, again) == len && !memcmp(again, p, len));
    }

    cf_pbnode node;
    if (!cf_pb_decode(&node, p, len)) {
        static cf_pblink links[CAP];
        size_t at = 0, count = 0;
        while (cf_pb_link(&node, &at, &links[count]))
            count++;
        assert(count == node.nlinks);
        uint8_t again[CAP];
        assert(cf_pb_encode(again, sizeof again, links, count, node.data,
                            node.data_len, node.has_data) == len);
        assert(!memcmp(again, p, len));
    }

    cf_unixfs u;
    if (!cf_unixfs_decode(&u, p, len)) {
        size_t at = 0, count = 0;
        uint64_t size;
        while (cf_unixfs_size(&u, &at, &size))
            count++;
        assert(count == u.nsizes && u.type <= CF_UFS_HAMT);
        assert(!u.data_len || (u.data >= p && u.data + u.data_len <= p + len));
    }
    free(p);
}

static void check_text(const char *in, size_t len)
{
    char *t = malloc(len + 1);
    assert(t);
    memcpy(t, in, len);
    t[len] = 0;
    cf_cid cid;
    if (!cf_cid_parse(&cid, t) && cid.version == 1) {
        char again[CF_CID_STR_MAX];
        cf_cid_format(&cid, again);
        assert(!strcmp(again, t)); // one text per CID
    }
    free(t);
}

static void fuzz_decoders(unsigned long iterations)
{
    uint8_t buf[CAP + 1];
    for (unsigned long i = 0; i < iterations; i++) {
        size_t len;
        if (i % 8 == 0) { // random bytes
            len = below(80);
            for (size_t j = 0; j < len; j++)
                buf[j] = (uint8_t)rnd();
        } else {
            len = hex(samples[below(sizeof samples / sizeof samples[0])], buf);
            for (size_t m = 1 + below(4); m > 0; m--)
                len = damage(buf, len);
        }
        check_bytes(buf, len);

        const char *t = texts[below(sizeof texts / sizeof texts[0])];
        len = strlen(t);
        memcpy(buf, t, len);
        for (size_t m = 1 + below(3); m > 0; m--)
            len = damage(buf, len);
        for (size_t j = 0; j < len; j++) // keep it a C string
            if (!buf[j])
                buf[j] = 'a';
        check_text((const char *)buf, len);
    }
}

static char root[256];

static void rm_rf(const char *path)
{
    DIR *d = opendir(path);
    if (!d) {
        unlink(path);
        return;
    }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        char sub[CF_PATH_MAX];
        snprintf(sub, sizeof sub, "%s/%s", path, e->d_name);
        rm_rf(sub);
    }
    closedir(d);
    rmdir(path);
}

typedef struct {
    cf_store *store;
    uint8_t nodes[64][CAP];
    size_t lens[64];
    size_t count;
} Dag;

static int keep(void *ctx, const cf_cid *cid, const uint8_t *block,
                size_t len)
{
    Dag *d = ctx;
    if (cid->codec == CF_DAG_PB && d->count < 64 && len <= CAP) {
        memcpy(d->nodes[d->count], block, len);
        d->lens[d->count++] = len;
    }
    return cf_store_put(d->store, cid, block, len);
}

static int count_out(void *ctx, const uint8_t *p, size_t len)
{
    (void)p;
    *(uint64_t *)ctx += len;
    return CF_OK;
}

static void fuzz_walk(unsigned long iterations)
{
    snprintf(root, sizeof root, "/tmp/cidforge-test-fuzz.%ld", (long)getpid());
    rm_rf(root);
    static cf_store s;
    assert(!cf_store_open(&s, root, true));
    static Dag d;
    d.store = &s;
    // 100 bytes, 4-byte chunks, fanout 3: 25 leaves, 4 levels of nodes.
    cf_import im;
    assert(!cf_import_init(&im, 4, 3, keep, &d));
    uint8_t data[100];
    for (size_t i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)rnd();
    assert(!cf_import_write(&im, data, sizeof data));
    cf_cid top;
    uint64_t size;
    assert(!cf_import_finish(&im, &top, &size));
    cf_import_free(&im);
    assert(d.count >= 10);

    cf_walk w;
    memset(&w, 0, sizeof w);
    w.store = &s;
    w.out = count_out;
    uint64_t out = 0;
    w.out_ctx = &out;
    assert(!cf_walk_file(&w, &top, &size) && size == 100 && out == 100);
    unsigned accepted = 0;
    for (unsigned long i = 0; i < iterations; i++) {
        uint8_t block[CAP + 1];
        size_t k = below(d.count), len = d.lens[k];
        memcpy(block, d.nodes[k], len);
        for (size_t m = 1 + below(3); m > 0; m--)
            len = damage(block, len);
        cf_cid cid;
        cf_cid_of(&cid, CF_DAG_PB, block, len);
        assert(!cf_store_put(&s, &cid, block, len));
        out = 0;
        int err = cf_walk_file(&w, &cid, &size);
        assert(err != CF_E_IO && err != CF_E_NOMEM);
        // Whatever passes is consistent: the bytes out are the size.
        if (!err) {
            assert(out == size);
            accepted++;
        }
    }
    rm_rf(root);
    printf("test_fuzz: walk: %lu damaged nodes, %u read as valid files\n",
           iterations, accepted);
}

int main(int argc, char **argv)
{
    unsigned long iterations = argc > 1 ? strtoul(argv[1], NULL, 10) : 200000;
    if (argc > 2)
        rng = strtoull(argv[2], NULL, 10) | 1;
    fuzz_decoders(iterations);
    fuzz_walk(iterations / 1000 < 50 ? 50 : iterations / 1000);
    printf("test_fuzz: ok (%lu iterations)\n", iterations);
    return 0;
}
