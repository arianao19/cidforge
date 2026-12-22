#include "import.h"
#include "testgen.h"

#undef NDEBUG // checks have side effects: never compile them out
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Root CIDs from Kubo 0.43.2 (ipfs/kubo:v0.43.2 in Docker):
//   ipfs add --cid-version=1 --chunker=size-CHUNK --max-file-links=LINKS
// of `gen SEED SIZE`. kubo_check.sh makes them again.
static const struct {
    uint64_t seed, size;
    size_t chunk, links;
    const char *cid;
} vectors[] = {
    {1, 0, 262144, 174, "bafkreihdwdcefgh4dqkjv67uzcmw7ojee6xedzdetojuzjevtenxquvyku"},
    {1, 1, 262144, 174, "bafkreigpvygueshxcqxxwf7ye3gxuumsqdrrev3wsduvpaynepopgwr774"},
    {1, 262144, 262144, 174, "bafkreiguxnxxlhspokdwjxhsn2enlnng7g6vnbh33sbx7f5qkm2jqpu2ly"},
    {1, 262145, 262144, 174, "bafybeiakbxiagprelr65u75xrdgxoabj3a2ltpjofqwbfsi2wnlhy2h2bq"},
    // 174 leaves: one level full; 175: two levels.
    {1, 45613056, 262144, 174, "bafybeigryh4a2sjzepzyc6es63w4qglnktfzurjissqhl7uatamnjplcmy"},
    {1, 45613057, 262144, 174, "bafybeig3uh73bhin4o5fmb62byi7e24xsvoircolxpde2qqk4fghahonsq"},
    {2, 50000000, 262144, 174, "bafybeigsmk7xvouicp7p552d53lbv43azvj4oazewc4rhy6mtgma7vhxka"},
    // 1-byte chunks: 174^2 leaves fill two levels; one more makes three.
    {3, 30276, 1, 174, "bafybeifgx6pakyae3lltlx2qzvkftcnw5xucxxotqkcrt5dqhicngbeqge"},
    {3, 30277, 1, 174, "bafybeibcnadfvtfholb3jggfn5vwqx4glgpyqel6xqhtq3xkzfa43y4c4e"},
    // Fanout 3: 10 leaves take three levels, 28 four.
    {4, 10, 1, 3, "bafybeibmd24ylevbrze3iuas7hvyehs3b4yoo2cvo4ivv4qt42vyksesau"},
    {4, 28, 1, 3, "bafybeie7tzwdchub4tdumxlghic5mmludquomq34vaj2s4q3vmanoby6sy"},
    {5, 3145729, 1048576, 174, "bafybeicnwesctnkqagfdnci2ynlpplbuv3ksgpqshbysnrv2xzgpji77dy"},
};

typedef struct {
    uint64_t blocks, leaves;
    size_t biggest_node;
    cf_cid last;
} Sink;

// Checks each block against its CID, as the store would, and counts.
static int sink(void *ctx, const cf_cid *cid, const uint8_t *block, size_t len)
{
    Sink *s = ctx;
    cf_cid check;
    cf_cid_of(&check, cid->codec, block, len);
    assert(cf_cid_equal(&check, cid) && cid->version == 1);
    if (cid->codec == CF_RAW) {
        s->leaves++;
    } else {
        cf_pbnode n;
        assert(!cf_pb_decode(&n, block, len) && n.nlinks >= 1);
        if (len > s->biggest_node)
            s->biggest_node = len;
    }
    s->blocks++;
    s->last = *cid;
    return CF_OK;
}

static uint64_t rng = 0x243f6a8885a308d3u;

static size_t below(size_t n)
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return (size_t)((rng * 0x2545f4914f6cdd1du) >> 33) % n;
}

static uint8_t buf[1 << 20];

// Feeds the input in pieces of random size, so where writes split the
// stream cannot matter.
static void run(size_t i)
{
    cf_import im;
    Sink s;
    memset(&s, 0, sizeof s);
    assert(!cf_import_init(&im, vectors[i].chunk, vectors[i].links, sink, &s));
    testgen g;
    testgen_init(&g, vectors[i].seed);
    uint64_t left = vectors[i].size;
    while (left) {
        size_t n = 1 + below(i & 1 ? 1000 : sizeof buf);
        if (n > left)
            n = (size_t)left;
        testgen_fill(&g, buf, n);
        assert(!cf_import_write(&im, buf, n));
        left -= n;
    }
    cf_cid root, want;
    uint64_t size;
    assert(!cf_import_finish(&im, &root, &size));
    cf_import_free(&im);
    char text[CF_CID_STR_MAX];
    cf_cid_format(&root, text);
    printf("test_import: %llu bytes: %s\n",
           (unsigned long long)vectors[i].size, text);
    assert(!cf_cid_parse(&want, vectors[i].cid));
    assert(!strcmp(text, vectors[i].cid) && cf_cid_equal(&root, &want));
    assert(size == vectors[i].size && cf_cid_equal(&s.last, &root));
    uint64_t chunks = (size + vectors[i].chunk - 1) / vectors[i].chunk;
    assert(s.leaves == (chunks ? chunks : 1));
}

static int refuse(void *ctx, const cf_cid *cid, const uint8_t *block,
                  size_t len)
{
    (void)ctx;
    (void)cid;
    (void)block;
    (void)len;
    return CF_E_IO;
}

static void test_limits(void)
{
    cf_import im;
    Sink s;
    memset(&s, 0, sizeof s);
    assert(cf_import_init(&im, 0, 174, sink, &s) == CF_E_TOOBIG);
    cf_import_free(&im);
    assert(cf_import_init(&im, CF_CHUNK_MAX + 1, 174, sink, &s) == CF_E_TOOBIG);
    cf_import_free(&im);
    assert(cf_import_init(&im, 1, 1, sink, &s) == CF_E_TOOBIG);
    cf_import_free(&im);
    assert(cf_import_init(&im, 1, CF_LINKS_MAX + 1, sink, &s) == CF_E_TOOBIG);
    cf_import_free(&im);

    // An error from the sink sticks.
    assert(!cf_import_init(&im, 4, 174, refuse, NULL));
    assert(cf_import_write(&im, "abcdefgh", 8) == CF_E_IO);
    assert(cf_import_write(&im, "a", 1) == CF_E_IO);
    cf_cid root;
    uint64_t size;
    assert(cf_import_finish(&im, &root, &size) == CF_E_IO);
    cf_import_free(&im);
}

int main(void)
{
    for (size_t i = 0; i < sizeof vectors / sizeof vectors[0]; i++)
        run(i);
    test_limits();
    puts("test_import: ok");
    return 0;
}
