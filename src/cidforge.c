#define _POSIX_C_SOURCE 200809L
#include "dag.h"
#include "dagpb.h"
#include "import.h"
#include "net.h"
#include "store.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include "os.h"
#else
#include <unistd.h>
#endif

// Exit codes; README.md lists them too.
enum {
    EXIT_OK = 0,
    EXIT_ERROR = 1,   // I/O, permissions, no store, out of memory, ...
    EXIT_USAGE = 2,   // bad arguments, including a malformed CID
    EXIT_BAD = 3,     // bytes fail a check: hash, dag-pb, UnixFS, DAG sizes
    EXIT_MISSING = 4  // a block the command needs is not in the store
};

static const char usage_text[] =
    "usage: cidforge [--store DIR] COMMAND [ARGS]\n"
    "  add [--chunk-size N] FILE|-   import a file, print its root CID\n"
    "  cat CID                       write the file to stdout\n"
    "  verify [CID]                  re-hash every block, or one file's DAG\n"
    "  block get CID                 write one block to stdout\n"
    "  block put [--codec raw|dag-pb] FILE|-\n"
    "                                store one block, print its CID\n"
    "  serve [--listen HOST:PORT]    serve blocks over HTTP (127.0.0.1:8080)\n"
    "  fetch [--timeout S] --peer HOST:PORT [--peer HOST:PORT]... CID\n"
    "                                copy a file's missing blocks from peers\n"
    "The store is --store DIR, else $CIDFORGE_STORE.\n";

static const char *command = "cidforge";

static int usage(const char *why)
{
    if (why)
        fprintf(stderr, "cidforge: %s\n", why);
    fputs(usage_text, stderr);
    return EXIT_USAGE;
}

static int exit_code(int err)
{
    switch (err) {
    case CF_OK:
        return EXIT_OK;
    case CF_E_NOTFOUND:
        return EXIT_MISSING;
    case CF_E_CORRUPT:
    case CF_E_VARINT:
    case CF_E_CID:
    case CF_E_VERSION:
    case CF_E_CODEC:
    case CF_E_HASH:
    case CF_E_PB:
    case CF_E_UNIXFS:
    case CF_E_DAG:
    case CF_E_DEPTH:
        return EXIT_BAD;
    default:
        return EXIT_ERROR;
    }
}

static const char *reason(int err)
{
    return err == CF_E_IO ? strerror(errno) : cf_strerror(err);
}

// "cidforge: COMMAND: WHAT: REASON"; returns the exit code for err.
static int fail(const char *what, int err)
{
    fprintf(stderr, "cidforge: %s: %s: %s\n", command, what, reason(err));
    return exit_code(err);
}

static const char *root;
static cf_store store;

// After the arguments are checked: a usage error must not create a store.
static int open_store(bool create)
{
    int err = cf_store_open(&store, root, create);
    if (err == CF_E_STORE && errno == ENOENT) {
        fprintf(stderr, "cidforge: %s: no store at %s\n", command, root);
        return EXIT_ERROR;
    }
    return err ? fail(root, err) : EXIT_OK;
}

static int parse_cid(const char *text, cf_cid *cid)
{
    int err = cf_cid_parse(cid, text);
    if (err) {
        fprintf(stderr, "cidforge: %s: %s: %s\n", command, text,
                cf_strerror(err));
        return EXIT_USAGE;
    }
    return EXIT_OK;
}

static bool out_failed;

static int write_out(void *ctx, const uint8_t *p, size_t len)
{
    (void)ctx;
    while (len) {
        ssize_t n = write(STDOUT_FILENO, p, len);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            out_failed = true;
            return CF_E_IO;
        }
        p += n;
        len -= (size_t)n;
    }
    return CF_OK;
}

static int open_input(const char *name)
{
    if (!strcmp(name, "-"))
        return STDIN_FILENO;
    return open(name, O_RDONLY);
}

// Reads up to len bytes; fewer only at the end of the input.
static ssize_t read_full(int fd, uint8_t *p, size_t len)
{
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return -1;
        if (n == 0)
            break;
        got += (size_t)n;
    }
    return (ssize_t)got;
}

// Bad data outranks missing blocks, which outrank other errors.
static int worse(int a, int b)
{
    static const int rank[] = {0, 1, 0, 3, 2};
    return rank[b] > rank[a] ? b : a;
}

static void report(void *ctx, const char *name, int err)
{
    int *worst = ctx;
    printf("%s: %s\n", name, reason(err));
    *worst = worse(*worst, err == CF_E_STORE ? EXIT_BAD : exit_code(err));
}

// stdout is buffered: a failed write may show only in ferror or fflush.
static int flush_stdout(int code)
{
    if (fflush(stdout) != 0 || ferror(stdout))
        return worse(code, fail("stdout", CF_E_IO));
    return code;
}

static int print_cid(const cf_cid *cid)
{
    char text[CF_CID_STR_MAX];
    cf_cid_format(cid, text);
    printf("%s\n", text);
    return flush_stdout(EXIT_OK);
}

static int put_block(void *ctx, const cf_cid *cid, const uint8_t *block,
                     size_t len)
{
    return cf_store_put(ctx, cid, block, len);
}

static uint8_t io_buf[256 * 1024];

static int cmd_add(int argc, char **argv)
{
    cf_store *s = &store;
    size_t chunk = CF_CHUNK_DEFAULT;
    if (argc == 3 && !strcmp(argv[0], "--chunk-size")) {
        char *end;
        errno = 0;
        unsigned long n = strtoul(argv[1], &end, 10);
        if (errno || *end || argv[1][0] < '1' || argv[1][0] > '9' ||
            n > CF_CHUNK_MAX)
            return usage("--chunk-size: want 1 to 1048576");
        chunk = (size_t)n;
        argc -= 2;
        argv += 2;
    }
    if (argc != 1)
        return usage("add: want one FILE or -");
    int code = open_store(true);
    if (code)
        return code;
    int fd = open_input(argv[0]);
    if (fd < 0)
        return fail(argv[0], CF_E_IO);
    cf_import im;
    int err = cf_import_init(&im, chunk, CF_LINKS_DEFAULT, put_block, s);
    ssize_t n = 0;
    while (!err && (n = read_full(fd, io_buf, sizeof io_buf)) > 0)
        err = cf_import_write(&im, io_buf, (size_t)n);
    int error = errno;
    if (fd != STDIN_FILENO)
        close(fd);
    if (!err && n < 0) {
        cf_import_free(&im);
        errno = error;
        return fail(argv[0], CF_E_IO);
    }
    cf_cid root;
    uint64_t size;
    if (!err)
        err = cf_import_finish(&im, &root, &size);
    cf_import_free(&im);
    if (err) // from the store: reading the input fails above
        return fail(s->root, err);
    return print_cid(&root);
}

static int cmd_cat(int argc, char **argv)
{
    cf_store *s = &store;
    cf_cid cid;
    if (argc != 1)
        return usage("cat: want one CID");
    int code = parse_cid(argv[0], &cid);
    if (!code)
        code = open_store(false);
    if (code)
        return code;
    cf_walk w;
    memset(&w, 0, sizeof w);
    w.store = s;
    w.out = write_out;
    uint64_t size;
    int err = cf_walk_file(&w, &cid, &size);
    if (out_failed)
        return fail("stdout", err);
    if (err) {
        char name[CF_CID_STR_MAX];
        cf_cid_format(&w.bad, name);
        return fail(name, err);
    }
    return EXIT_OK;
}

static int cmd_verify(int argc, char **argv)
{
    cf_store *s = &store;
    int worst = EXIT_OK;
    if (argc > 1)
        return usage("verify: want at most one CID");
    cf_cid cid;
    int code = argc ? parse_cid(argv[0], &cid) : EXIT_OK;
    if (!code)
        code = open_store(false);
    if (code)
        return code;
    if (argc == 1) {
        cf_walk w;
        memset(&w, 0, sizeof w);
        w.store = s;
        w.report = report;
        w.report_ctx = &worst;
        uint64_t size;
        int err = cf_walk_file(&w, &cid, &size);
        worst = flush_stdout(worst);
        if (err == CF_E_IO || err == CF_E_NOMEM) {
            char name[CF_CID_STR_MAX];
            cf_cid_format(&w.bad, name);
            return worse(worst, fail(name, err));
        }
        fprintf(stderr, "cidforge: verify: %llu blocks read, %llu bad\n",
                (unsigned long long)w.blocks, (unsigned long long)w.problems);
        return worst;
    }
    unsigned removed, kept;
    int err = cf_store_sweep(s, &removed, &kept);
    if (err)
        return fail("tmp", err);
    if (removed || kept)
        fprintf(stderr,
                "cidforge: verify: temp files: %u left by crashes removed, "
                "%u kept\n",
                removed, kept);
    uint64_t blocks;
    err = cf_store_check(s, report, &worst, &blocks);
    worst = flush_stdout(worst);
    if (err)
        return worse(worst, fail("blocks", err));
    fprintf(stderr, "cidforge: verify: %llu blocks, %s\n",
            (unsigned long long)blocks, worst ? "problems above" : "all intact");
    return worst;
}

static int cmd_block(int argc, char **argv)
{
    cf_store *s = &store;
    if (argc >= 1 && !strcmp(argv[0], "get")) {
        cf_cid cid;
        if (argc != 2)
            return usage("block get: want one CID");
        int code = parse_cid(argv[1], &cid);
        if (!code)
            code = open_store(false);
        if (code)
            return code;
        uint8_t *data;
        size_t len;
        int err = cf_store_get(s, &cid, &data, &len);
        if (err)
            return fail(argv[1], err);
        err = write_out(NULL, data, len);
        free(data);
        return err ? fail("stdout", err) : EXIT_OK;
    }
    if (argc < 1 || strcmp(argv[0], "put"))
        return usage("block: want get or put");
    unsigned codec = CF_RAW;
    argc--;
    argv++;
    if (argc == 3 && !strcmp(argv[0], "--codec")) {
        if (!strcmp(argv[1], "raw"))
            codec = CF_RAW;
        else if (!strcmp(argv[1], "dag-pb"))
            codec = CF_DAG_PB;
        else
            return usage("--codec: want raw or dag-pb");
        argc -= 2;
        argv += 2;
    }
    if (argc != 1)
        return usage("block put: want one FILE or -");
    int code = open_store(true);
    if (code)
        return code;
    int fd = open_input(argv[0]);
    if (fd < 0)
        return fail(argv[0], CF_E_IO);
    // One byte past the limit tells a block that is too big.
    static uint8_t block[CF_BLOCK_MAX + 1];
    ssize_t n = read_full(fd, block, sizeof block);
    int error = errno;
    if (fd != STDIN_FILENO)
        close(fd);
    errno = error;
    if (n < 0)
        return fail(argv[0], CF_E_IO);
    if ((size_t)n > CF_BLOCK_MAX)
        return fail(argv[0], CF_E_TOOBIG);
    cf_pbnode node;
    int err = codec == CF_DAG_PB ? cf_pb_decode(&node, block, (size_t)n)
                                 : CF_OK;
    if (err)
        return fail(argv[0], err);
    cf_cid cid;
    cf_cid_of(&cid, codec, block, (size_t)n);
    if ((err = cf_store_put(s, &cid, block, (size_t)n)))
        return fail(s->root, err);
    return print_cid(&cid);
}

static int cmd_serve(int argc, char **argv)
{
    const char *addr = "127.0.0.1:8080";
    if (argc == 2 && !strcmp(argv[0], "--listen")) {
        addr = argv[1];
        argc -= 2;
    }
    if (argc || !cf_net_addr_valid(addr))
        return usage("serve: want [--listen HOST:PORT]");
    int code = open_store(false);
    if (code)
        return code;
    cf_net_init();
    unsigned port;
    const char *why;
    int fd = cf_net_listen(addr, &port, &why);
    if (fd < 0) {
        fprintf(stderr, "cidforge: serve: %s: %s\n", addr, why);
        return EXIT_ERROR;
    }
    fprintf(stderr, "cidforge: serve: listening on %.*s:%u\n",
            (int)(strrchr(addr, ':') - addr), addr, port);
    return fail("poll", cf_serve(&store, fd));
}

static void peer_failed(void *ctx, const cf_peer *peer, const cf_cid *cid,
                        const char *why)
{
    char name[CF_CID_STR_MAX];
    (void)ctx;
    cf_cid_format(cid, name);
    fprintf(stderr, "cidforge: fetch: %s: %s: %s\n", peer->addr, name, why);
}

static int cmd_fetch(int argc, char **argv)
{
    enum { PEERS_MAX = 16 };
    static cf_peer peers[PEERS_MAX];
    static uint8_t buf[CF_BLOCK_MAX];
    size_t npeers = 0;
    unsigned long timeout = 30;
    while (argc > 2 && argv[0][0] == '-') {
        if (!strcmp(argv[0], "--peer")) {
            if (npeers == PEERS_MAX)
                return usage("fetch: at most 16 peers");
            if (!cf_net_addr_valid(argv[1]))
                return usage("--peer: want HOST:PORT");
            peers[npeers].addr = argv[1];
            peers[npeers++].fd = -1;
        } else if (!strcmp(argv[0], "--timeout")) {
            char *end;
            errno = 0;
            timeout = strtoul(argv[1], &end, 10);
            if (errno || *end || argv[1][0] < '1' || argv[1][0] > '9' ||
                timeout > 3600)
                return usage("--timeout: want 1 to 3600 seconds");
        } else {
            break;
        }
        argc -= 2;
        argv += 2;
    }
    if (argc != 1 || !npeers)
        return usage("fetch: want --peer HOST:PORT and one CID");
    cf_cid cid;
    int code = parse_cid(argv[0], &cid);
    if (!code)
        code = open_store(true);
    if (code)
        return code;
    cf_net_init();
    cf_fetch f;
    memset(&f, 0, sizeof f);
    f.store = &store;
    f.peers = peers;
    f.npeers = npeers;
    f.timeout_ms = (int)timeout * 1000;
    f.report = peer_failed;
    f.buf = buf;
    cf_walk w;
    memset(&w, 0, sizeof w);
    w.store = &store;
    w.fetch = cf_fetch_block;
    w.fetch_ctx = &f;
    uint64_t start = cf_now_ms(), size;
    int err = cf_walk_file(&w, &cid, &size);
    for (size_t i = 0; i < npeers; i++)
        cf_net_close(peers[i].fd);
    if (err) {
        char name[CF_CID_STR_MAX];
        cf_cid_format(&w.bad, name);
        return fail(name, err);
    }
    fprintf(stderr,
            "cidforge: fetch: %llu blocks, %llu fetched (%llu bytes) in "
            "%llu ms\n",
            (unsigned long long)w.blocks, (unsigned long long)f.fetched,
            (unsigned long long)f.bytes,
            (unsigned long long)(cf_now_ms() - start));
    return EXIT_OK;
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    os_main_init(&argc, &argv);
#endif
    root = getenv("CIDFORGE_STORE");
    int i = 1;
    if (i < argc && (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help"))) {
        fputs(usage_text, stdout);
        return EXIT_OK;
    }
    if (i + 1 < argc && !strcmp(argv[i], "--store")) {
        root = argv[i + 1];
        i += 2;
    }
    if (i == argc)
        return usage(NULL);
    command = argv[i++];
    if (!root || !*root)
        return usage("no store: give --store DIR or set CIDFORGE_STORE");
    int (*run)(int, char **) =
        !strcmp(command, "add")      ? cmd_add
        : !strcmp(command, "cat")    ? cmd_cat
        : !strcmp(command, "verify") ? cmd_verify
        : !strcmp(command, "block")  ? cmd_block
        : !strcmp(command, "serve")  ? cmd_serve
        : !strcmp(command, "fetch")  ? cmd_fetch
                                     : NULL;
    if (!run)
        return usage("unknown command");
    return run(argc - i, argv + i);
}
