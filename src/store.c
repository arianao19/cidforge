#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE // F_FULLFSYNC is hidden under strict POSIX
#endif
#include "store.h"
#include "fdio.h"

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
#include <unistd.h>
#endif

// The Makefile sets _FILE_OFFSET_BITS=64; without it a 32-bit system could
// not even stat a file over 2 GiB.
typedef char cf_off_t_is_64_bits[sizeof(off_t) >= 8 ? 1 : -1];

// Files of the store are opened without following a link, and without
// waiting for a writer should one be a FIFO.
enum { READ_FLAGS = O_RDONLY | O_NOFOLLOW | O_NONBLOCK };

static const char version_text[] = "cidforge store 1\n";

static bool path(char out[CF_PATH_MAX], const char *fmt, const char *a,
                 const char *b)
{
    int n = snprintf(out, CF_PATH_MAX, fmt, a, b);
    if (n < 0 || n >= CF_PATH_MAX) {
        errno = ENAMETOOLONG;
        return false;
    }
    return true;
}

static bool is_link(const char *file)
{
    struct stat st;
    int error = errno;
    bool link = lstat(file, &st) == 0 && S_ISLNK(st.st_mode);
    errno = error;
    return link;
}

// The shard directory and file of a block.
static bool block_path(const cf_store *s, const cf_cid *cid,
                       char dir[CF_PATH_MAX], char file[CF_PATH_MAX])
{
    char name[CF_CID_STR_MAX], shard[3];
    cf_cid_format(cid, name);
    size_t len = strlen(name);
    shard[0] = name[len - 3];
    shard[1] = name[len - 2];
    shard[2] = 0;
    return path(dir, "%s/blocks/%s", s->root, shard) &&
           path(file, "%s/%s", dir, name);
}

static bool durable(int fd)
{
#ifdef F_FULLFSYNC
    // Darwin's fsync stops at the drive's volatile cache; F_FULLFSYNC flushes
    // it. Fall back to fsync only where it is not supported: after EIO the
    // data may be lost, and a later fsync can still return 0.
    if (fcntl(fd, F_FULLFSYNC) == 0)
        return true;
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY)
        return false;
#endif
    return fsync(fd) == 0;
}

// Enough before the rename: the bytes reach the disk before the name does,
// and the full flush in sync_dir then covers both.
static bool ordered(int fd)
{
#ifdef F_BARRIERFSYNC
    if (fcntl(fd, F_BARRIERFSYNC) == 0)
        return true;
    if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY)
        return false;
#endif
    return durable(fd);
}

static bool sync_dir(const char *dir)
{
#ifdef _WIN32
    // Renames are write-through (os_rename) and NTFS journals directory
    // changes; a directory cannot be flushed without write access to it.
    (void)dir;
    return true;
#else
    int fd = open(dir, O_RDONLY);
    if (fd < 0)
        return false;
    // Some systems cannot fsync a directory: EINVAL, or EBADF for a
    // read-only descriptor (PostgreSQL's fsync_fname allows both). fd was
    // just opened, so EBADF cannot mean a stale descriptor here.
    bool ok = durable(fd) || errno == EINVAL || errno == EBADF;
    close(fd);
    return ok;
#endif
}

// Writers hold this on their temp file until the rename; a sweeper that
// gets it knows no writer is left.
static bool try_lock(int fd)
{
    struct flock lock;
    memset(&lock, 0, sizeof lock);
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    return fcntl(fd, F_SETLK, &lock) == 0;
}

static bool make_dir(const char *dir, bool *made)
{
    *made = mkdir(dir, 0755) == 0;
    if (*made || errno == EEXIST)
        return true;
    // Some systems say EACCES, not EEXIST, in a directory we cannot write.
    int error = errno;
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode))
        return true;
    errno = error;
    return false;
}

enum { RETRY = -1 };

// Temp file, sync, rename, sync the directory: after a crash the name holds
// the whole block or nothing.
static int write_file(cf_store *s, const char *dir, const char *file,
                      const uint8_t *data, size_t len)
{
    char tmp[CF_PATH_MAX], tag[48];
    int fd = -1;
    for (unsigned i = 0; i < 64 && fd < 0; i++) {
        snprintf(tag, sizeof tag, "%ld.%u", (long)getpid(), s->seq++);
        if (!path(tmp, "%s/tmp/%s", s->root, tag))
            return CF_E_IO;
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, 0644);
        if (fd < 0 && errno != EEXIST)
            return CF_E_IO;
        if (fd >= 0 && !try_lock(fd)) { // a sweeper got it first
            close(fd);
            fd = -1;
        }
    }
    if (fd < 0)
        return CF_E_IO;
    bool renamed = cf_write_full(fd, data, len) && ordered(fd) &&
                   rename(tmp, file) == 0;
    int error = errno;
    bool closed = close(fd) == 0;
    if (!renamed) {
        unlink(tmp);
        errno = error;
        // A sweeper removed the file between our open and lock.
        return error == ENOENT ? RETRY : CF_E_IO;
    }
    error = errno;
    // The name is in place: sync it even if close failed, then say so.
    bool synced = sync_dir(dir);
    if (!closed)
        errno = error;
    return closed && synced ? CF_OK : CF_E_IO;
}

static int put_file(cf_store *s, const char *dir, const char *file,
                    const uint8_t *data, size_t len)
{
    int err = write_file(s, dir, file, data, len);
    if (err == RETRY)
        err = write_file(s, dir, file, data, len);
    if (err == RETRY) {
        errno = ENOENT;
        err = CF_E_IO;
    }
    return err;
}

static const char b32[] = "abcdefghijklmnopqrstuvwxyz234567";

// Makes what is missing of ROOT, blocks/, the 1024 shards and tmp/, and
// syncs each directory that gained an entry. Shards are made up front: a
// writer that found a shard another writer had just made could not know
// whether its entry in blocks/ was on disk yet.
static int make_layout(cf_store *s)
{
    char dir[CF_PATH_MAX], sub[CF_PATH_MAX], shard[3] = {0};
    bool made, root_changed = false, blocks_changed = false;
    if (!make_dir(s->root, &made) || !path(dir, "%s/%s", s->root, "..") ||
        (made && !sync_dir(dir)) || !path(dir, "%s/%s", s->root, "blocks") ||
        !make_dir(dir, &made))
        return CF_E_IO;
    root_changed = made;
    for (int i = 0; i < 32 * 32; i++) {
        shard[0] = b32[i / 32];
        shard[1] = b32[i % 32];
        if (!path(sub, "%s/%s", dir, shard) || !make_dir(sub, &made))
            return CF_E_IO;
        blocks_changed |= made;
    }
    if ((blocks_changed && !sync_dir(dir)) ||
        !path(dir, "%s/%s", s->root, "tmp") || !make_dir(dir, &made))
        return CF_E_IO;
    root_changed |= made;
    return !root_changed || sync_dir(s->root) ? CF_OK : CF_E_IO;
}

int cf_store_open(cf_store *s, const char *root, bool create)
{
    memset(s, 0, sizeof *s);
    char file[CF_PATH_MAX];
    if (!path(s->root, "%s%s", root, "") ||
        !path(file, "%s/%s", root, "VERSION"))
        return CF_E_IO;
    // VERSION comes first when opening, so nothing is made in a directory
    // that is refused, and last when creating, so it names a whole layout.
    char text[sizeof version_text];
    int fd = open(file, READ_FLAGS);
    if (fd < 0 && errno == ENOENT && create) {
        int err = make_layout(s);
        return err ? err
                   : put_file(s, root, file, (const uint8_t *)version_text,
                              sizeof version_text - 1);
    }
    if (fd < 0)
        return errno == ENOENT ? CF_E_STORE : CF_E_IO;
    struct stat st;
    if (fstat(fd, &st) == 0 && !S_ISREG(st.st_mode)) {
        close(fd);
        errno = EINVAL;
        return CF_E_STORE;
    }
    // One byte more than the text: a longer file is caught too.
    ssize_t n = cf_read_full(fd, (uint8_t *)text, sizeof text);
    int error = errno;
    close(fd);
    if (n < 0) {
        errno = error;
        return CF_E_IO;
    }
    if (n != sizeof version_text - 1 || memcmp(text, version_text, (size_t)n)) {
        errno = EINVAL;
        return CF_E_STORE;
    }
    return create ? make_layout(s) : CF_OK; // what was lost of it comes back
}

static int read_block(const char *file, const cf_cid *cid, uint8_t **data,
                      size_t *len)
{
    *data = NULL;
    *len = 0;
    // A link in the block's place is not followed. One in the shard's place
    // is: the hash still guards the bytes, and verify reports the link.
    int fd = open(file, READ_FLAGS);
    if (fd < 0)
        return errno == ENOENT ? CF_E_NOTFOUND : is_link(file) ? CF_E_STORE
                                                                : CF_E_IO;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int error = errno;
        close(fd);
        errno = error;
        return CF_E_IO;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > CF_BLOCK_MAX) {
        close(fd);
        return CF_E_CORRUPT;
    }
    // One byte more than the size: a file that grew is caught too.
    size_t want = (size_t)st.st_size + 1;
    uint8_t *buf = malloc(want);
    if (!buf) {
        close(fd);
        return CF_E_NOMEM;
    }
    ssize_t n = cf_read_full(fd, buf, want);
    int error = errno;
    close(fd);
    if (n < 0) {
        free(buf);
        errno = error;
        return CF_E_IO;
    }
    size_t got = (size_t)n;
    cf_cid have;
    cf_cid_of(&have, cid->codec, buf, got);
    if (got != want - 1 || !cf_cid_equal(&have, cid)) {
        free(buf);
        return CF_E_CORRUPT;
    }
    *data = buf;
    *len = got;
    return CF_OK;
}

int cf_store_get(cf_store *s, const cf_cid *cid, uint8_t **data, size_t *len)
{
    char dir[CF_PATH_MAX], file[CF_PATH_MAX];
    *data = NULL;
    *len = 0;
    if (!cf_cid_valid(cid))
        return CF_E_CODEC;
    if (!block_path(s, cid, dir, file))
        return CF_E_IO;
    return read_block(file, cid, data, len);
}

int cf_store_put(cf_store *s, const cf_cid *cid, const uint8_t *data,
                 size_t len)
{
    if (!cf_cid_valid(cid))
        return CF_E_CODEC;
    if (len > CF_BLOCK_MAX)
        return CF_E_TOOBIG;
    cf_cid have;
    cf_cid_of(&have, cid->codec, data, len);
    if (!cf_cid_equal(&have, cid))
        return CF_E_CORRUPT;
    char dir[CF_PATH_MAX], file[CF_PATH_MAX];
    if (!block_path(s, cid, dir, file))
        return CF_E_IO;
    uint8_t *old;
    size_t old_len;
    int err = read_block(file, cid, &old, &old_len);
    free(old);
    // Present and intact: another writer may not have synced its rename
    // yet, and this caller is told the block is safe.
    if (err == CF_OK)
        return sync_dir(dir) ? CF_OK : CF_E_IO;
    if (err != CF_E_NOTFOUND && err != CF_E_CORRUPT)
        return err; // unreadable
    return put_file(s, dir, file, data, len);
}

static bool is_dot(const char *name)
{
    return !strcmp(name, ".") || !strcmp(name, "..");
}

// A directory itself, not a link to one.
static bool real_dir(const char *dir)
{
    struct stat st;
    return lstat(dir, &st) == 0 && S_ISDIR(st.st_mode);
}

// readdir's NULL means the end or an error; only errno tells them apart.
static struct dirent *next(DIR *d)
{
    errno = 0;
    return readdir(d);
}

// The names write_file gives its temp files: digits, a dot, digits.
static bool temp_name(const char *name)
{
    size_t pid = strspn(name, "0123456789");
    size_t seq = pid && name[pid] == '.' ? strspn(name + pid + 1, "0123456789")
                                         : 0;
    return seq && !name[pid + 1 + seq];
}

// A canonical block name in the right shard; anything else does not belong.
static bool block_name(const char *shard, const char *name, cf_cid *cid)
{
    char canon[CF_CID_STR_MAX];
    if (cf_cid_parse(cid, name) || cid->version != 1)
        return false;
    cf_cid_format(cid, canon);
    size_t len = strlen(canon);
    return !strcmp(canon, name) && shard[0] == canon[len - 3] &&
           shard[1] == canon[len - 2] && !shard[2];
}

static int check_shard(cf_store *s, const char *shard, cf_report_fn report,
                       void *ctx, uint64_t *blocks)
{
    char dir[CF_PATH_MAX], file[CF_PATH_MAX], rel[CF_PATH_MAX];
    if (!path(dir, "%s/blocks/%s", s->root, shard) ||
        !path(rel, "blocks/%s%s", shard, ""))
        return CF_E_IO;
    if (!real_dir(dir)) { // a file, or a link out of the store
        report(ctx, rel, CF_E_STORE);
        return CF_OK;
    }
    DIR *d = opendir(dir);
    if (!d)
        return CF_E_IO;
    struct dirent *e;
    int err = CF_OK;
    while (!err && (e = next(d))) {
        if (is_dot(e->d_name))
            continue;
        cf_cid cid;
        if (!block_name(shard, e->d_name, &cid)) {
            if (path(rel, "blocks/%s/%s", shard, e->d_name))
                report(ctx, rel, CF_E_STORE);
            continue;
        }
        (*blocks)++;
        uint8_t *data = NULL;
        size_t len;
        err = path(file, "%s/%s", dir, e->d_name)
                  ? read_block(file, &cid, &data, &len)
                  : CF_E_IO;
        free(data);
        if (err && err != CF_E_NOMEM) {
            report(ctx, e->d_name, err); // errno still says why for CF_E_IO
            err = CF_OK;
        }
    }
    int error = errno; // from readdir, or kept from the failure
    closedir(d);
    errno = error;
    return err ? err : error ? CF_E_IO : CF_OK;
}

int cf_store_check(cf_store *s, cf_report_fn report, void *ctx,
                   uint64_t *blocks)
{
    char dir[CF_PATH_MAX], rel[CF_PATH_MAX];
    *blocks = 0;
    if (!path(dir, "%s/%s", s->root, "blocks"))
        return CF_E_IO;
    if (!real_dir(dir)) {
        errno = ENOTDIR;
        return CF_E_STORE;
    }
    DIR *d = opendir(dir);
    if (!d)
        return CF_E_IO;
    struct dirent *e;
    int err = CF_OK;
    while (!err && (e = next(d))) {
        const char *n = e->d_name;
        if (is_dot(n))
            continue;
        if (strlen(n) == 2 && strchr(b32, n[0]) &&
            strchr(b32, n[1]))
            err = check_shard(s, n, report, ctx, blocks);
        else if (path(rel, "blocks/%s%s", n, ""))
            report(ctx, rel, CF_E_STORE);
    }
    int error = errno; // from readdir, or kept from check_shard
    closedir(d);
    errno = error;
    return err ? err : error ? CF_E_IO : CF_OK;
}

// Removes only regular files under a temp name whose lock it can take: a
// file anyone else put in tmp/, or a link, stays.
int cf_store_sweep(cf_store *s, unsigned *removed, unsigned *kept)
{
    char dir[CF_PATH_MAX], file[CF_PATH_MAX];
    *removed = *kept = 0;
    if (!path(dir, "%s/%s", s->root, "tmp"))
        return CF_E_IO;
    struct stat st;
    if (lstat(dir, &st) != 0)
        return errno == ENOENT ? CF_OK : CF_E_IO;
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return CF_E_STORE;
    }
    DIR *d = opendir(dir);
    if (!d)
        return CF_E_IO;
    struct dirent *e;
    while ((e = next(d))) {
        if (is_dot(e->d_name))
            continue;
        int fd = -1;
        if (temp_name(e->d_name) && path(file, "%s/%s", dir, e->d_name) &&
            lstat(file, &st) == 0 && S_ISREG(st.st_mode))
            fd = open(file, O_RDWR | O_NOFOLLOW);
        if (fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
            try_lock(fd) && unlink(file) == 0)
            (*removed)++;
        else
            (*kept)++;
        if (fd >= 0)
            close(fd);
    }
    int error = errno;
    closedir(d);
    errno = error;
    return error ? CF_E_IO : CF_OK;
}
