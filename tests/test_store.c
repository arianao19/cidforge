#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE // mkdtemp is hidden under strict POSIX
#endif
#if defined(__NetBSD__) && !defined(_NETBSD_SOURCE)
#define _NETBSD_SOURCE // symlink is hidden under strict POSIX
#endif
#include "dag.h"
#include "dagpb.h"
#include "store.h"

#undef NDEBUG // checks have side effects: never compile them out
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef _WIN32
#include "os.h"
#else
#include <dirent.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#include "testdir.h"

static char base[1024], root[1088];

static const char *at(const char *rel)
{
    static char p[2][CF_PATH_MAX];
    static int which;
    which ^= 1;
    snprintf(p[which], sizeof p[which], "%s/%s", root, rel);
    return p[which];
}

static void write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(data, 1, len, f) == len && fclose(f) == 0);
}

static size_t read_file(const char *path, uint8_t *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    assert(f);
    size_t n = fread(buf, 1, cap, f);
    fclose(f);
    return n;
}

static void block_file(const cf_cid *cid, char out[CF_PATH_MAX])
{
    char name[CF_CID_STR_MAX];
    cf_cid_format(cid, name);
    size_t len = strlen(name);
    snprintf(out, CF_PATH_MAX, "%s/blocks/%c%c/%s", root, name[len - 3],
             name[len - 2], name);
}

typedef struct {
    size_t bytes;
    int fail; // returned by every call
} Out;

static int count_out(void *ctx, const uint8_t *p, size_t len)
{
    Out *o = ctx;
    (void)p;
    o->bytes += len;
    return o->fail;
}

static int problems;
static char last_problem[CF_PATH_MAX];
static int last_err;

static void report(void *ctx, const char *name, int err)
{
    (void)ctx;
    problems++;
    snprintf(last_problem, sizeof last_problem, "%s", name);
    last_err = err;
}

static void check(int want_problems, uint64_t want_blocks)
{
    cf_store s;
    uint64_t blocks;
    problems = 0;
    assert(!cf_store_open(&s, root, false));
    assert(!cf_store_check(&s, report, NULL, &blocks));
    assert(problems == want_problems && blocks == want_blocks);
}

static void expect_get(cf_store *s, const cf_cid *cid, int want,
                       const void *data, size_t len)
{
    uint8_t *got;
    size_t got_len;
    assert(cf_store_get(s, cid, &got, &got_len) == want);
    if (!want)
        assert(got_len == len && !memcmp(got, data, len));
    else
        assert(!got && !got_len);
    free(got);
}

static void test_open(void)
{
    cf_store s;
    assert(cf_store_open(&s, root, false) == CF_E_STORE && errno == ENOENT);
    assert(!cf_store_open(&s, root, true));
    assert(!cf_store_open(&s, root, true));
    assert(!cf_store_open(&s, root, false));
    uint8_t text[64];
    size_t n = read_file(at("VERSION"), text, sizeof text);
    assert(n == 17 && !memcmp(text, "cidforge store 1\n", 17));
    write_file(at("VERSION"), "cidforge store 2\n", 17);
    assert(cf_store_open(&s, root, false) == CF_E_STORE);
    assert(cf_store_open(&s, root, true) == CF_E_STORE);
    write_file(at("VERSION"), "cidforge store 1\nX", 18);
    assert(cf_store_open(&s, root, false) == CF_E_STORE);
    write_file(at("VERSION"), "cidforge store 1", 16);
    assert(cf_store_open(&s, root, false) == CF_E_STORE);
    write_file(at("VERSION"), "cidforge store 1\n", 17);
    assert(cf_store_open(&s, "/nonexistent-cidforge/x", true) == CF_E_IO);
    // All 1024 shards exist from the start; a lost tmp/ comes back.
    DIR *d = opendir(at("blocks"));
    struct dirent *e;
    int shards = 0;
    while ((e = readdir(d)))
        shards += strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    closedir(d);
    assert(shards == 1024);
    assert(rmdir(at("tmp")) == 0 && rmdir(at("blocks/zz")) == 0);
    assert(!cf_store_open(&s, root, true));
    struct stat st;
    assert(stat(at("blocks/zz"), &st) == 0 && S_ISDIR(st.st_mode));
    assert(stat(at("tmp"), &st) == 0 && S_ISDIR(st.st_mode));
}

// A directory with another VERSION is refused before anything is made in it.
static void test_other_version(void)
{
    char dir[1100], sub[1200];
    cf_store s;
    struct stat st;
    snprintf(dir, sizeof dir, "%s/foreign", base);
    assert(mkdir(dir, 0755) == 0);
    snprintf(sub, sizeof sub, "%s/VERSION", dir);
    write_file(sub, "cidforge store 2\n", 17);
    assert(cf_store_open(&s, dir, true) == CF_E_STORE);
    snprintf(sub, sizeof sub, "%s/blocks", dir);
    assert(stat(sub, &st) != 0 && errno == ENOENT);
    snprintf(sub, sizeof sub, "%s/tmp", dir);
    assert(stat(sub, &st) != 0 && errno == ENOENT);
}

static void test_blocks(void)
{
    cf_store s;
    assert(!cf_store_open(&s, root, false));
    cf_cid a, b, wrong;
    cf_cid_of(&a, CF_RAW, "hello", 5);
    cf_cid_of(&b, CF_DAG_PB, "\x0a\x02\x08\x01", 4);
    cf_cid_of(&wrong, CF_RAW, "other", 5);
    expect_get(&s, &a, CF_E_NOTFOUND, NULL, 0);
    assert(!cf_store_put(&s, &a, (const uint8_t *)"hello", 5));
    assert(!cf_store_put(&s, &a, (const uint8_t *)"hello", 5)); // again
    assert(!cf_store_put(&s, &b, (const uint8_t *)"\x0a\x02\x08\x01", 4));
    expect_get(&s, &a, CF_OK, "hello", 5);
    expect_get(&s, &b, CF_OK, "\x0a\x02\x08\x01", 4);
    // The same digest under the other codec is another block.
    cf_cid a_pb = a;
    a_pb.codec = CF_DAG_PB;
    expect_get(&s, &a_pb, CF_E_NOTFOUND, NULL, 0);
    assert(cf_store_put(&s, &wrong, (const uint8_t *)"hello", 5) ==
           CF_E_CORRUPT);
    expect_get(&s, &wrong, CF_E_NOTFOUND, NULL, 0);
    static uint8_t big[CF_BLOCK_MAX + 1];
    cf_cid bigcid;
    cf_cid_of(&bigcid, CF_RAW, big, sizeof big);
    assert(cf_store_put(&s, &bigcid, big, sizeof big) == CF_E_TOOBIG);
    cf_cid_of(&bigcid, CF_RAW, big, CF_BLOCK_MAX);
    assert(!cf_store_put(&s, &bigcid, big, CF_BLOCK_MAX));
    expect_get(&s, &bigcid, CF_OK, big, CF_BLOCK_MAX);
    check(0, 3);

    // Flip one byte: reads fail, check names the block, put repairs it.
    char file[CF_PATH_MAX], name[CF_CID_STR_MAX];
    block_file(&a, file);
    cf_cid_format(&a, name);
    write_file(file, "hellO", 5);
    expect_get(&s, &a, CF_E_CORRUPT, NULL, 0);
    check(1, 3);
    assert(!strcmp(last_problem, name) && last_err == CF_E_CORRUPT);
    // Also while a reader has the damaged file open.
    int held = open(file, O_RDONLY);
    assert(held >= 0);
    assert(!cf_store_put(&s, &a, (const uint8_t *)"hello", 5));
    close(held);
    expect_get(&s, &a, CF_OK, "hello", 5);
    // Truncated, then empty.
    write_file(file, "hel", 3);
    expect_get(&s, &a, CF_E_CORRUPT, NULL, 0);
    write_file(file, "", 0);
    expect_get(&s, &a, CF_E_CORRUPT, NULL, 0);
    check(1, 3);
    // Over the size limit, and a directory where a block should be.
    write_file(file, big, sizeof big);
    expect_get(&s, &a, CF_E_CORRUPT, NULL, 0);
    unlink(file);
    assert(mkdir(file, 0755) == 0);
    expect_get(&s, &a, CF_E_CORRUPT, NULL, 0);
    rmdir(file);
    expect_get(&s, &a, CF_E_NOTFOUND, NULL, 0);
    check(0, 2);
    assert(!cf_store_put(&s, &a, (const uint8_t *)"hello", 5));
    check(0, 3);

    // Files that are not blocks are reported, never read as blocks.
    char other[CF_PATH_MAX];
    write_file(at("blocks/README"), "x", 1);
    check(1, 3);
    assert(!strcmp(last_problem, "blocks/README") && last_err == CF_E_STORE);
    unlink(at("blocks/README"));
    assert(mkdir(at("blocks/aa"), 0755) == 0 || errno == EEXIST);
    write_file(at("blocks/aa/notacid"), "x", 1);
    check(1, 3);
    unlink(at("blocks/aa/notacid"));
    // A real block, in the wrong shard.
    snprintf(other, sizeof other, "%s/blocks/aa/%s", root, name);
    write_file(other, "hello", 5);
    check(1, 3);
    unlink(other);
    // A CIDv0 name for a block: only the canonical CIDv1 name belongs.
    write_file(at("blocks/aa/QmUNLLsPACCz1vLxQVkXqqLX5R1X345qqfHbsf67hvA3Nn"),
               "x", 1);
    check(1, 3);
    unlink(at("blocks/aa/QmUNLLsPACCz1vLxQVkXqqLX5R1X345qqfHbsf67hvA3Nn"));
    check(0, 3);
}

static void test_temp_files(void)
{
    cf_store s;
    assert(!cf_store_open(&s, root, false));
    // A crash between write and rename leaves a temp file: never a block,
    // and removed by a sweep.
    write_file(at("tmp/99999.0"), "half a blo", 10);
    write_file(at("tmp/99999.1"), "", 0);
    check(0, 3);
    unsigned removed, kept;
    assert(!cf_store_sweep(&s, &removed, &kept));
    assert(removed == 2 && kept == 0);
    assert(!cf_store_sweep(&s, &removed, &kept));
    assert(removed == 0 && kept == 0);
#ifndef _WIN32
    // A temp file a live writer holds stays.
    int ready[2], go[2];
    assert(pipe(ready) == 0 && pipe(go) == 0);
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        int fd = open(at("tmp/424242.0"), O_WRONLY | O_CREAT | O_EXCL, 0644);
        struct flock lock;
        memset(&lock, 0, sizeof lock);
        lock.l_type = F_WRLCK;
        lock.l_whence = SEEK_SET;
        char c = 0;
        if (fd < 0 || fcntl(fd, F_SETLK, &lock) != 0 ||
            write(ready[1], &c, 1) != 1 || read(go[0], &c, 1) != 1)
            _exit(1);
        _exit(0);
    }
    char c;
    assert(read(ready[0], &c, 1) == 1);
    assert(!cf_store_sweep(&s, &removed, &kept));
    assert(removed == 0 && kept == 1);
    assert(write(go[1], "", 1) == 1);
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
           WEXITSTATUS(status) == 0);
    // The writer died without renaming: now it goes.
    assert(!cf_store_sweep(&s, &removed, &kept));
    assert(removed == 1 && kept == 0);
    close(ready[0]);
    close(ready[1]);
    close(go[0]);
    close(go[1]);
#endif
    // Puts leave no temp files behind.
    cf_cid c2;
    cf_cid_of(&c2, CF_RAW, "more", 4);
    assert(!cf_store_put(&s, &c2, (const uint8_t *)"more", 4));
    DIR *d = opendir(at("tmp"));
    struct dirent *e;
    int entries = 0;
    while ((e = readdir(d)))
        entries += strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
    closedir(d);
    assert(entries == 0);
    check(0, 4);
}

#ifndef _WIN32
// verify removes only temp files it made, and follows no symbolic link out
// of the store: whatever lies outside stays as it was.
static void test_foreign_files(void)
{
    cf_store s;
    assert(!cf_store_open(&s, root, false));
    char outside[2048], out_file[CF_PATH_MAX], link[CF_PATH_MAX];
    snprintf(outside, sizeof outside, "%s/outside", base);
    snprintf(out_file, sizeof out_file, "%s/77.0", outside);
    assert(mkdir(outside, 0700) == 0);
    write_file(out_file, "keep", 4);

    write_file(at("tmp/notes"), "mine", 4); // lockable, but not a temp name
    write_file(at("tmp/123.4"), "left", 4);
    assert(symlink(out_file, at("tmp/55.1")) == 0);
    unsigned removed, kept;
    assert(!cf_store_sweep(&s, &removed, &kept));
    assert(removed == 1 && kept == 2);
    uint8_t buf[16];
    assert(read_file(at("tmp/notes"), buf, sizeof buf) == 4);
    assert(read_file(out_file, buf, sizeof buf) == 4);
    unlink(at("tmp/notes"));
    unlink(at("tmp/55.1"));

    // tmp itself a link to a directory outside: not swept at all.
    snprintf(link, sizeof link, "%s", at("tmp"));
    assert(rename(link, at("tmp.real")) == 0);
    assert(symlink(outside, link) == 0);
    assert(cf_store_sweep(&s, &removed, &kept) == CF_E_STORE);
    assert(read_file(out_file, buf, sizeof buf) == 4);
    unlink(link);
    assert(rename(at("tmp.real"), link) == 0);

    // A block file that is a link to a copy of the block outside.
    cf_cid a;
    cf_cid_of(&a, CF_RAW, "hello", 5);
    char file[CF_PATH_MAX], copy[CF_PATH_MAX];
    block_file(&a, file);
    snprintf(copy, sizeof copy, "%s/hello", outside);
    write_file(copy, "hello", 5);
    unlink(file);
    assert(symlink(copy, file) == 0);
    uint8_t *got;
    size_t len;
    assert(cf_store_get(&s, &a, &got, &len) == CF_E_STORE && !got);
    check(1, 4);
    assert(last_err == CF_E_STORE);
    unlink(file);
    assert(!cf_store_put(&s, &a, (const uint8_t *)"hello", 5));

    // A FIFO with no writer, as a block and as VERSION: opening it must not
    // wait for one. The alarm ends the test if it does.
    alarm(30);
    unlink(file);
    assert(mkfifo(file, 0600) == 0);
    assert(cf_store_get(&s, &a, &got, &len) == CF_E_CORRUPT && !got);
    assert(!cf_store_put(&s, &a, (const uint8_t *)"hello", 5));
    assert(rename(at("VERSION"), at("VERSION.real")) == 0);
    assert(mkfifo(at("VERSION"), 0600) == 0);
    cf_store other;
    assert(cf_store_open(&other, root, false) == CF_E_STORE);
    assert(rename(at("VERSION.real"), at("VERSION")) == 0);
    alarm(0);

    // A shard that is a link to a directory outside holding a block.
    char shard[CF_PATH_MAX];
    snprintf(shard, sizeof shard, "%s/blocks/zz", root);
    rmdir(shard);
    char name[CF_CID_STR_MAX], planted[CF_PATH_MAX];
    cf_cid_format(&a, name);
    snprintf(planted, sizeof planted, "%s/%s", outside, name);
    write_file(planted, "hello", 5);
    assert(symlink(outside, shard) == 0);
    check(1, 4);
    assert(!strcmp(last_problem, "blocks/zz") && last_err == CF_E_STORE);
    unlink(shard);
    assert(mkdir(shard, 0755) == 0);

    // blocks itself a link: refused.
    assert(rename(at("blocks"), at("blocks.real")) == 0);
    assert(symlink(at("blocks.real"), at("blocks")) == 0);
    uint64_t blocks;
    assert(cf_store_check(&s, report, NULL, &blocks) == CF_E_STORE);
    unlink(at("blocks"));
    assert(rename(at("blocks.real"), at("blocks")) == 0);
    check(0, 4);
    rm_rf(outside);
}

static void test_read_only(void)
{
    if (geteuid() == 0) {
        puts("test_store: read-only store skipped as root");
        return;
    }
    cf_store s;
    assert(!cf_store_open(&s, root, false));
    write_file(at("tmp/99999.2"), "left", 4);
    const char *dirs[] = {"", "/blocks", "/tmp"};
    char dir[CF_PATH_MAX];
    DIR *d = opendir(at("blocks"));
    struct dirent *e;
    while ((e = readdir(d))) // every shard too
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
            snprintf(dir, sizeof dir, "%s/blocks/%s", root, e->d_name);
            assert(chmod(dir, 0555) == 0);
        }
    closedir(d);
    for (int i = 0; i < 3; i++) {
        snprintf(dir, sizeof dir, "%s%s", root, dirs[i]);
        assert(chmod(dir, 0555) == 0);
    }
    assert(chmod(at("tmp/99999.2"), 0444) == 0);

    cf_cid a, fresh;
    cf_cid_of(&a, CF_RAW, "hello", 5);
    cf_cid_of(&fresh, CF_RAW, "fresh", 5);
    assert(!cf_store_open(&s, root, false));
    assert(!cf_store_open(&s, root, true)); // nothing to create
    expect_get(&s, &a, CF_OK, "hello", 5);
    assert(!cf_store_put(&s, &a, (const uint8_t *)"hello", 5)); // present
    assert(cf_store_put(&s, &fresh, (const uint8_t *)"fresh", 5) == CF_E_IO);
    assert(errno == EACCES);
    unsigned removed, kept;
    assert(!cf_store_sweep(&s, &removed, &kept));
    assert(removed == 0 && kept == 1);
    check(0, 4);
    // A shard check cannot read stops the check, and errno says why.
    char shard[CF_PATH_MAX];
    snprintf(shard, sizeof shard, "%s/blocks/aa", root);
    assert(chmod(shard, 0) == 0);
    uint64_t blocks;
    errno = 0;
    assert(cf_store_check(&s, report, NULL, &blocks) == CF_E_IO);
    assert(errno == EACCES);
    assert(chmod(shard, 0555) == 0);

    for (int i = 0; i < 3; i++) {
        snprintf(dir, sizeof dir, "%s%s", root, dirs[i]);
        assert(chmod(dir, 0755) == 0);
    }
    d = opendir(at("blocks"));
    while ((e = readdir(d)))
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
            snprintf(dir, sizeof dir, "%s/blocks/%s", root, e->d_name);
            assert(chmod(dir, 0755) == 0);
        }
    closedir(d);
    unlink(at("tmp/99999.2"));
}
#endif

// A file of three raw leaves under one node, read back and then damaged.
static void test_walk(void)
{
    cf_store s;
    assert(!cf_store_open(&s, root, false));
    cf_cid leaf[3], node;
    const char *parts[3] = {"abc", "defg", "h"};
    for (int i = 0; i < 3; i++) {
        cf_cid_of(&leaf[i], CF_RAW, parts[i], strlen(parts[i]));
        assert(!cf_store_put(&s, &leaf[i], (const uint8_t *)parts[i],
                             strlen(parts[i])));
    }
    // Encoded with the import code's encoders, as Kubo would write it.
    cf_pblink links[3];
    uint64_t sizes[3] = {3, 4, 1};
    memset(links, 0, sizeof links);
    for (int i = 0; i < 3; i++) {
        links[i].cid = leaf[i];
        links[i].name = (const uint8_t *)"";
        links[i].has_name = links[i].has_tsize = true;
        links[i].tsize = sizes[i];
    }
    uint8_t ufs[64], block[512];
    size_t ulen = cf_unixfs_file(ufs, sizeof ufs, 8, sizes, 3);
    size_t len = cf_pb_encode(block, sizeof block, links, 3, ufs, ulen, true);
    cf_cid_of(&node, CF_DAG_PB, block, len);
    assert(!cf_store_put(&s, &node, block, len));

    cf_walk w;
    memset(&w, 0, sizeof w);
    w.store = &s;
    uint64_t size;
    assert(!cf_walk_file(&w, &node, &size) && size == 8 && w.blocks == 4);

    // A missing leaf, then a damaged one: stop mode names the first.
    char file[CF_PATH_MAX];
    block_file(&leaf[1], file);
    unlink(file);
    assert(cf_walk_file(&w, &node, &size) == CF_E_NOTFOUND);
    assert(cf_cid_equal(&w.bad, &leaf[1]));
    block_file(&leaf[2], file);
    write_file(file, "X", 1);
    // Report mode goes on past each bad block and counts them all.
    problems = 0;
    w.report = report;
    assert(cf_walk_file(&w, &node, &size) == CF_E_NOTFOUND);
    assert(problems == 2 && w.problems == 2 && last_err == CF_E_CORRUPT);
    // Output and report together: nothing after the first problem, or the
    // output would not be a prefix of the file.
    Out o = {0, CF_OK};
    w.out = count_out;
    w.out_ctx = &o;
    assert(cf_walk_file(&w, &node, &size) == CF_E_NOTFOUND && o.bytes == 3);
    w.report = NULL;
    assert(!cf_store_put(&s, &leaf[1], (const uint8_t *)"defg", 4));
    assert(!cf_store_put(&s, &leaf[2], (const uint8_t *)"h", 1));
    o.bytes = 0;
    assert(!cf_walk_file(&w, &node, &size) && size == 8 && o.bytes == 8);
    // Any error from the output comes back as it is.
    o.fail = CF_E_TOOBIG;
    assert(cf_walk_file(&w, &node, &size) == CF_E_TOOBIG);
    w.report = report;
    assert(cf_walk_file(&w, &node, &size) == CF_E_TOOBIG);
    w.report = NULL;
    w.out = NULL;

    // Inline data needs a filesize that counts it: absent means 0.
    cf_cid odd_node;
    len = 0;
    static const uint8_t no_size[] = {0x0a, 0x05, 0x08, 0x02, 0x12, 0x01, 0x58};
    cf_cid_of(&odd_node, CF_DAG_PB, no_size, sizeof no_size);
    assert(!cf_store_put(&s, &odd_node, no_size, sizeof no_size));
    assert(cf_walk_file(&w, &odd_node, &size) == CF_E_DAG);
    // Links of a file node have empty names.
    links[2].name = (const uint8_t *)"x"; // last, as names sort
    links[2].name_len = 1;
    ulen = cf_unixfs_file(ufs, sizeof ufs, 8, sizes, 3);
    len = cf_pb_encode(block, sizeof block, links, 3, ufs, ulen, true);
    assert(len);
    cf_cid_of(&odd_node, CF_DAG_PB, block, len);
    assert(!cf_store_put(&s, &odd_node, block, len));
    assert(cf_walk_file(&w, &odd_node, &size) == CF_E_UNIXFS);
    links[2].name = (const uint8_t *)"";
    links[2].name_len = 0;

    // A node whose sizes disagree with its children is refused.
    sizes[1] = 5;
    ulen = cf_unixfs_file(ufs, sizeof ufs, 9, sizes, 3);
    len = cf_pb_encode(block, sizeof block, links, 3, ufs, ulen, true);
    cf_cid_of(&node, CF_DAG_PB, block, len);
    assert(!cf_store_put(&s, &node, block, len));
    assert(cf_walk_file(&w, &node, &size) == CF_E_DAG);
    assert(cf_cid_equal(&w.bad, &node));
    // filesize not the sum of blocksizes.
    sizes[1] = 4;
    ulen = cf_unixfs_file(ufs, sizeof ufs, 9, sizes, 3);
    len = cf_pb_encode(block, sizeof block, links, 3, ufs, ulen, true);
    cf_cid_of(&node, CF_DAG_PB, block, len);
    assert(!cf_store_put(&s, &node, block, len));
    assert(cf_walk_file(&w, &node, &size) == CF_E_DAG);
    // An empty child: refused, it would let a walk do work for no output.
    sizes[1] = 0;
    ulen = cf_unixfs_file(ufs, sizeof ufs, 4, sizes, 3);
    len = cf_pb_encode(block, sizeof block, links, 3, ufs, ulen, true);
    cf_cid_of(&node, CF_DAG_PB, block, len);
    assert(!cf_store_put(&s, &node, block, len));
    assert(cf_walk_file(&w, &node, &size) == CF_E_DAG);
    // A CID built by hand with another codec: refused, never read.
    cf_cid odd = leaf[0];
    odd.codec = 0x71;
    assert(cf_walk_file(&w, &odd, &size) == CF_E_CODEC);
    uint8_t *got;
    size_t got_len;
    assert(cf_store_get(&s, &odd, &got, &got_len) == CF_E_CODEC && !got);
    assert(cf_store_put(&s, &odd, (const uint8_t *)"abc", 3) == CF_E_CODEC);
    odd.codec = 0x80;
    assert(cf_store_get(&s, &odd, &got, &got_len) == CF_E_CODEC);
    links[0].cid = odd;
    assert(!cf_pb_encode(block, sizeof block, links, 1, NULL, 0, false));
    // A directory is not a file.
    cf_cid dir;
    cf_cid_of(&dir, CF_DAG_PB, "\x0a\x02\x08\x01", 4);
    assert(cf_walk_file(&w, &dir, &size) == CF_E_NOTFILE);

    // A chain deeper than CF_DEPTH_MAX: each node links the one below.
    cf_cid below = leaf[0];
    uint64_t one = 3;
    for (int depth = 0; depth <= CF_DEPTH_MAX; depth++) {
        links[0].cid = below;
        links[0].tsize = 3;
        ulen = cf_unixfs_file(ufs, sizeof ufs, 3, &one, 1);
        len = cf_pb_encode(block, sizeof block, links, 1, ufs, ulen, true);
        cf_cid_of(&below, CF_DAG_PB, block, len);
        assert(!cf_store_put(&s, &below, block, len));
        if (depth == CF_DEPTH_MAX - 1)
            assert(!cf_walk_file(&w, &below, &size) && size == 3);
    }
    assert(cf_walk_file(&w, &below, &size) == CF_E_DEPTH);
}

int main(void)
{
    testdir_make(base, sizeof base, "cidforge-test-store");
    snprintf(root, sizeof root, "%s/store", base);
    test_open();
    test_other_version();
    test_blocks();
    test_temp_files();
#ifndef _WIN32
    test_foreign_files();
    test_read_only();
#endif
    test_walk();
    rm_rf(base);
    puts("test_store: ok");
    return 0;
}
