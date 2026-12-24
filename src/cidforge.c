#define _POSIX_C_SOURCE 200809L
#include "dag.h"
#include "dagpb.h"
#include "fdio.h"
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

static const char version_line[] = "cidforge 0.1.0-dev\n";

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
    "The store is --store DIR, else $CIDFORGE_STORE.\n"
    "cidforge --version prints the version.\n";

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

static int fail_cid(const cf_cid *cid, int err)
{
    char name[CF_CID_STR_MAX];
    cf_cid_format(cid, name);
    return fail(name, err);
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

// A decimal number from 1 to max: no sign, no space, no leading zero.
static bool parse_number(const char *text, unsigned long max,
                         unsigned long *n)
{
    char *end;
    if (text[0] < '1' || text[0] > '9')
        return false;
    errno = 0;
    *n = strtoul(text, &end, 10);
    return !errno && !*end && *n <= max;
}

static bool out_failed;

static int write_out(void *ctx, const uint8_t *p, size_t len)
{
    (void)ctx;
    if (cf_write_full(STDOUT_FILENO, p, len))
        return CF_OK;
    out_failed = true;
    return CF_E_IO;
}

static int open_input(const char *name)
{
    if (!strcmp(name, "-"))
        return STDIN_FILENO;
    return open(name, O_RDONLY);
}

// Bad data outranks missing blocks, which outrank other errors.
static int worse(int a, int b)
{
    static const int rank[] = {0, 1, 0, 3, 2};
    return rank[b] > rank[a] ? b : a;
}

// name may be a stranger's file name: nothing in it reaches the terminal as
// a control sequence or a line of its own.
static void report(void *ctx, const char *name, int err)
{
    int *worst = ctx;
    const char *why = reason(err);
    for (; *name; name++)
        putchar(*name >= 0x20 && *name <= 0x7e ? *name : '?');
    printf(": %s\n", why);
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
    unsigned long chunk = CF_CHUNK_DEFAULT;
    if (argc == 3 && !strcmp(argv[0], "--chunk-size")) {
        if (!parse_number(argv[1], CF_CHUNK_MAX, &chunk))
            return usage("--chunk-size: want 1 to 1048576");
        argc -= 2;
        argv += 2;
    }
    if (argc != 1)
        return usage("add: want one FILE or -");
    int fd = open_input(argv[0]);
    if (fd < 0)
        return fail(argv[0], CF_E_IO);
    // Read before the store is opened: a directory opens but does not read,
    // and input that fails must not create a store.
    ssize_t n = cf_read_full(fd, io_buf, sizeof io_buf);
    if (n < 0)
        return fail(argv[0], CF_E_IO);
    int code = open_store(true);
    if (code)
        return code;
    cf_import im;
    int err = cf_import_init(&im, (size_t)chunk, CF_LINKS_DEFAULT, put_block,
                             s);
    while (!err && n > 0) {
        err = cf_import_write(&im, io_buf, (size_t)n);
        if (!err)
            n = cf_read_full(fd, io_buf, sizeof io_buf);
    }
    cf_cid cid;
    uint64_t size;
    if (!err && !n)
        err = cf_import_finish(&im, &cid, &size);
    int error = errno;
    if (fd != STDIN_FILENO)
        close(fd);
    cf_import_free(&im);
    errno = error;
    if (n < 0)
        return fail(argv[0], CF_E_IO);
    if (err) // from the store
        return fail(s->root, err);
    return print_cid(&cid);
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
    return err ? fail_cid(&w.bad, err) : EXIT_OK;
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
        if (err == CF_E_IO || err == CF_E_NOMEM)
            return worse(worst, fail_cid(&w.bad, err));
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
            (unsigned long long)blocks,
            worst ? "problems above" : "all intact");
    return worst;
}

static int block_get(int argc, char **argv)
{
    cf_cid cid;
    if (argc != 1)
        return usage("block get: want one CID");
    int code = parse_cid(argv[0], &cid);
    if (!code)
        code = open_store(false);
    if (code)
        return code;
    uint8_t *data;
    size_t len;
    int err = cf_store_get(&store, &cid, &data, &len);
    if (err)
        return fail(argv[0], err);
    err = write_out(NULL, data, len);
    free(data);
    return err ? fail("stdout", err) : EXIT_OK;
}

static int block_put(int argc, char **argv)
{
    cf_store *s = &store;
    unsigned codec = CF_RAW;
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
    // The store is opened last: input that fails must not create one.
    int fd = open_input(argv[0]);
    if (fd < 0)
        return fail(argv[0], CF_E_IO);
    // One byte past the limit tells a block that is too big.
    static uint8_t block[CF_BLOCK_MAX + 1];
    ssize_t n = cf_read_full(fd, block, sizeof block);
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
    int code = open_store(true);
    if (code)
        return code;
    cf_cid cid;
    cf_cid_of(&cid, codec, block, (size_t)n);
    if ((err = cf_store_put(s, &cid, block, (size_t)n)))
        return fail(s->root, err);
    return print_cid(&cid);
}

static int cmd_block(int argc, char **argv)
{
    if (argc >= 1 && !strcmp(argv[0], "get"))
        return block_get(argc - 1, argv + 1);
    if (argc >= 1 && !strcmp(argv[0], "put"))
        return block_put(argc - 1, argv + 1);
    return usage("block: want get or put");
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

// The options of fetch into f, leaving the CID in argv.
static int fetch_options(int *argc, char ***argv, cf_fetch *f)
{
    enum { PEERS_MAX = 16 };
    static cf_peer peers[PEERS_MAX];
    unsigned long timeout = 30;
    f->peers = peers;
    for (; *argc > 2; *argc -= 2, *argv += 2) {
        const char *name = (*argv)[0], *value = (*argv)[1];
        if (!strcmp(name, "--peer")) {
            if (f->npeers == PEERS_MAX)
                return usage("fetch: at most 16 peers");
            if (!cf_net_addr_valid(value))
                return usage("--peer: want HOST:PORT");
            peers[f->npeers].addr = value;
            peers[f->npeers++].fd = -1;
        } else if (!strcmp(name, "--timeout")) {
            if (!parse_number(value, 3600, &timeout))
                return usage("--timeout: want 1 to 3600 seconds");
        } else {
            break;
        }
    }
    f->timeout_ms = (int)timeout * 1000;
    if (*argc != 1 || !f->npeers)
        return usage("fetch: want --peer HOST:PORT and one CID");
    return EXIT_OK;
}

static int cmd_fetch(int argc, char **argv)
{
    static uint8_t buf[CF_BLOCK_MAX];
    cf_fetch f;
    memset(&f, 0, sizeof f);
    f.store = &store;
    f.report = peer_failed;
    f.buf = buf;
    int code = fetch_options(&argc, &argv, &f);
    if (code)
        return code;
    cf_cid cid;
    code = parse_cid(argv[0], &cid);
    if (!code)
        code = open_store(true);
    if (code)
        return code;
    cf_net_init();
    cf_walk w;
    memset(&w, 0, sizeof w);
    w.store = &store;
    w.fetch = cf_fetch_block;
    w.fetch_ctx = &f;
    uint64_t start = cf_now_ms(), size;
    int err = cf_walk_file(&w, &cid, &size);
    int error = errno;
    for (size_t i = 0; i < f.npeers; i++)
        cf_net_close(f.peers[i].fd);
    errno = error; // a close can fail too: FreeBSD gives ECONNRESET
    if (err)
        return fail_cid(&w.bad, err);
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
        return flush_stdout(EXIT_OK);
    }
    if (i < argc && !strcmp(argv[i], "--version")) {
        fputs(version_line, stdout);
        return flush_stdout(EXIT_OK);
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
