// Win32 behind the POSIX calls in os.h. Built everywhere so the Makefile
// needs no platform switch; empty outside Windows.
#define OS_IMPL // declarations only: no macros over the names used below
#include "os.h"

#ifdef _WIN32
#include <io.h>
#include <limits.h>
#include <shellapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// One byte far past any real data: other lockers are excluded, reads and
// writes through other handles are not (Windows range locks are mandatory).
#define LOCK_OFFSET UINT64_C(0x4000000000000000)

enum { WPATH = 4096 };

#ifndef WSA_FLAG_NO_HANDLE_INHERIT
#define WSA_FLAG_NO_HANDLE_INHERIT 0x80
#endif

static int fail_errno(int error)
{
    errno = error;
    return -1;
}

static int win_errno(DWORD error)
{
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH:
    case ERROR_BAD_NET_NAME:
    case ERROR_INVALID_NAME:
        return ENOENT;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return EEXIST;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_PRIVILEGE_NOT_HELD:
    case ERROR_CANT_ACCESS_FILE:
    case ERROR_WRITE_PROTECT:
        return EACCES;
    case ERROR_LOCK_VIOLATION:
        return EAGAIN;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return ENOSPC;
    case ERROR_FILE_TOO_LARGE:
        return EFBIG;
    case ERROR_INVALID_HANDLE:
        return EBADF;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return ENOMEM;
    case ERROR_DIRECTORY:
        return ENOTDIR;
    case ERROR_DIR_NOT_EMPTY:
        return ENOTEMPTY;
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA:
        return EPIPE;
    case ERROR_TOO_MANY_OPEN_FILES:
        return EMFILE;
    case ERROR_FILENAME_EXCED_RANGE:
        return ENAMETOOLONG;
    case ERROR_INVALID_PARAMETER:
    case ERROR_INVALID_FUNCTION:
    case ERROR_NOT_SUPPORTED:
        return EINVAL;
    default:
        return EIO;
    }
}

static int fail_win(void)
{
    return fail_errno(win_errno(GetLastError()));
}

static HANDLE handle_of(int fd)
{
    if (fd >= 0 && fd <= 2)
        return GetStdHandle(fd == 0   ? STD_INPUT_HANDLE
                            : fd == 1 ? STD_OUTPUT_HANDLE
                                      : STD_ERROR_HANDLE);
    return (HANDLE)(intptr_t)fd;
}

// Handles are multiples of 4 well below 2^31; anything else is refused.
static int fd_of(HANDLE handle)
{
    intptr_t value = (intptr_t)handle;
    if (value <= 2 || value > INT_MAX) {
        CloseHandle(handle);
        return fail_errno(EMFILE);
    }
    return (int)value;
}

static int wsa_errno(int error)
{
    switch (error) {
    case WSAEWOULDBLOCK:
        return EAGAIN;
    case WSAEINTR:
        return EINTR;
    case WSAEINPROGRESS:
        return EINPROGRESS;
    case WSAEALREADY:
        return EALREADY;
    case WSAENOTCONN:
        return ENOTCONN;
    case WSAEISCONN:
        return EISCONN;
    case WSAECONNREFUSED:
        return ECONNREFUSED;
    case WSAECONNRESET:
        return ECONNRESET;
    case WSAECONNABORTED:
        return ECONNABORTED;
    case WSAESHUTDOWN:
        return EPIPE;
    case WSAEADDRINUSE:
        return EADDRINUSE;
    case WSAEADDRNOTAVAIL:
        return EADDRNOTAVAIL;
    case WSAEAFNOSUPPORT:
    case WSAEPFNOSUPPORT:
        return EAFNOSUPPORT;
    case WSAENOTSOCK:
        return ENOTSOCK;
    case WSAENOBUFS:
        return ENOBUFS;
    case WSAEMFILE:
        return EMFILE;
    case WSAEACCES:
        return EACCES;
    case WSAENETUNREACH:
    case WSAENETDOWN:
        return ENETUNREACH;
    case WSAEHOSTUNREACH:
        return EHOSTUNREACH;
    case WSAETIMEDOUT:
        return ETIMEDOUT;
    case WSAEINVAL:
    case WSAEFAULT:
        return EINVAL;
    default:
        return EIO;
    }
}

static int fail_wsa(void)
{
    return fail_errno(wsa_errno(WSAGetLastError()));
}

// Sockets and file handles share one number space; this tells them apart
// for close and fcntl.
enum { SOCKETS_MAX = 256 };
static SOCKET sockets[SOCKETS_MAX];
static unsigned socket_count;

static bool is_socket(int fd)
{
    for (unsigned i = 0; i < socket_count; i++)
        if (sockets[i] == (SOCKET)(intptr_t)fd)
            return true;
    return false;
}

static int socket_add(SOCKET s)
{
    if (s > (SOCKET)INT_MAX || socket_count == SOCKETS_MAX) {
        closesocket(s);
        return fail_errno(EMFILE);
    }
    sockets[socket_count++] = s;
    return (int)s;
}

static void socket_remove(int fd)
{
    for (unsigned i = 0; i < socket_count; i++)
        if (sockets[i] == (SOCKET)(intptr_t)fd) {
            sockets[i] = sockets[--socket_count];
            return;
        }
}

// UTF-8 to UTF-16. Long paths get the \\?\ prefix, which also needs a full
// path; short ones stay as given so relative and drive-relative paths work.
static bool wpath(const char *path, wchar_t *out)
{
    if (!path || !*path) {
        errno = ENOENT;
        return false;
    }
    if (!strcmp(path, "/dev/null"))
        path = "NUL";
    wchar_t given[WPATH];
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, given,
                            WPATH) <= 0) {
        errno = GetLastError() == ERROR_INSUFFICIENT_BUFFER ? ENAMETOOLONG
                                                            : EINVAL;
        return false;
    }
    // Already extended: Windows takes it as is, without turning / into \.
    if (!wcsncmp(given, L"\\\\?\\", 4)) {
        for (wchar_t *c = given; *c; c++)
            if (*c == L'/')
                *c = L'\\';
        wcscpy(out, given);
        return true;
    }
    if (wcslen(given) < MAX_PATH - 12) {
        wcscpy(out, given);
        return true;
    }
    DWORD len = GetFullPathNameW(given, WPATH - 8, out + 4, NULL);
    if (!len || len >= WPATH - 8) {
        errno = ENAMETOOLONG;
        return false;
    }
    if (out[4] == L'\\' && out[5] == L'\\') { // \\server\share -> \\?\UNC\...
        memmove(out + 8, out + 6, (len - 1) * sizeof(wchar_t));
        memcpy(out, L"\\\\?\\UNC\\", 8 * sizeof(wchar_t));
    } else {
        memcpy(out, L"\\\\?\\", 4 * sizeof(wchar_t));
    }
    return true;
}

static int stat_handle(HANDLE h, struct os_stat *st)
{
    memset(st, 0, sizeof *st);
    // FILE_TYPE_UNKNOWN with an error set: not a valid handle at all.
    SetLastError(NO_ERROR);
    DWORD type = GetFileType(h);
    if (type == FILE_TYPE_UNKNOWN && GetLastError() != NO_ERROR)
        return fail_win();
    if (type != FILE_TYPE_DISK) {
        st->st_mode = 0600;
        return 0;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(h, &info))
        return fail_win();
    st->st_size = (int64_t)((uint64_t)info.nFileSizeHigh << 32 |
                            info.nFileSizeLow);
    st->st_mode = (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                      ? S_IFLNK
                  : (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                      ? S_IFDIR
                      : S_IFREG;
    st->st_mode |= (info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 0444
                                                                    : 0644;
    return 0;
}

static int stat_path(const char *path, struct os_stat *st, DWORD flags)
{
    wchar_t w[WPATH];
    if (!wpath(path, w))
        return -1;
    HANDLE h = CreateFileW(w, FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE |
                               FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | flags, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail_win();
    int result = stat_handle(h, st);
    CloseHandle(h);
    return result;
}

int os_stat(const char *path, struct os_stat *st)
{
    return stat_path(path, st, 0);
}

// The reparse point itself, which reads as S_IFLNK.
int os_lstat(const char *path, struct os_stat *st)
{
    return stat_path(path, st, FILE_FLAG_OPEN_REPARSE_POINT);
}

int os_fstat(int fd, struct os_stat *st)
{
    return stat_handle(handle_of(fd), st);
}

// mode is ignored: new files inherit the ACL of their directory.
int os_open(const char *path, int flags, ...)
{
    wchar_t w[WPATH];
    if (!wpath(path, w))
        return -1;
    int rw = flags & (O_RDONLY | O_WRONLY | O_RDWR);
    DWORD access = FILE_READ_ATTRIBUTES;
    if (rw != O_WRONLY)
        access |= GENERIC_READ;
    if (rw != O_RDONLY)
        access |= GENERIC_WRITE;
    DWORD disposition = OPEN_EXISTING;
    if ((flags & O_CREAT) && (flags & O_EXCL))
        disposition = CREATE_NEW;
    else if ((flags & O_CREAT) && (flags & O_TRUNC))
        disposition = CREATE_ALWAYS;
    else if (flags & O_CREAT)
        disposition = OPEN_ALWAYS;
    else if (flags & O_TRUNC)
        disposition = TRUNCATE_EXISTING;
    // Share delete so a held file can be renamed over or unlinked, as on POSIX.
    // Only read-only opens reach directories, as open(dir, O_RDONLY) does.
    DWORD attributes = FILE_ATTRIBUTE_NORMAL;
    if (rw == O_RDONLY)
        attributes |= FILE_FLAG_BACKUP_SEMANTICS;
    if (flags & O_NOFOLLOW)
        attributes |= FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE h = CreateFileW(w, access,
                           FILE_SHARE_READ | FILE_SHARE_WRITE |
                               FILE_SHARE_DELETE,
                           NULL, disposition, attributes, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail_win();
    BY_HANDLE_FILE_INFORMATION info;
    if ((flags & O_NOFOLLOW) &&
        (!GetFileInformationByHandle(h, &info) ||
         (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(h);
        return fail_errno(ELOOP);
    }
    return fd_of(h);
}

int os_close(int fd)
{
    if (is_socket(fd)) {
        socket_remove(fd);
        return closesocket((SOCKET)(intptr_t)fd) == 0 ? 0 : fail_wsa();
    }
    return CloseHandle(handle_of(fd)) ? 0 : fail_errno(EBADF);
}

ssize_t os_read(int fd, void *buf, size_t len)
{
    DWORD got = 0;
    if (len > INT_MAX) // ssize_t is 32 bits on 32-bit Windows
        len = INT_MAX;
    if (!ReadFile(handle_of(fd), buf, (DWORD)len, &got, NULL)) {
        DWORD error = GetLastError();
        // A pipe whose writers are gone reads as end of file, as on POSIX.
        return error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF
                   ? 0
                   : fail_errno(win_errno(error));
    }
    return (ssize_t)got;
}

ssize_t os_write(int fd, const void *buf, size_t len)
{
    DWORD put = 0;
    if (len > INT_MAX)
        len = INT_MAX;
    if (!WriteFile(handle_of(fd), buf, (DWORD)len, &put, NULL))
        return fail_win();
    return (ssize_t)put;
}

int os_fsync(int fd)
{
    HANDLE h = handle_of(fd);
    if (GetFileType(h) != FILE_TYPE_DISK)
        return fail_errno(EINVAL);
    return FlushFileBuffers(h) ? 0 : fail_win();
}

int os_fcntl(int fd, int cmd, ...)
{
    va_list args;
    va_start(args, cmd);
    if (cmd == F_GETFL || cmd == F_SETFL) {
        // Only O_NONBLOCK on sockets; F_GETFL reports nothing set.
        u_long on = cmd == F_SETFL && (va_arg(args, int) & O_NONBLOCK) != 0;
        va_end(args);
        if (cmd == F_GETFL)
            return 0;
        if (!is_socket(fd))
            return fail_errno(EINVAL);
        if (ioctlsocket((SOCKET)(intptr_t)fd, FIONBIO, &on) != 0)
            return fail_wsa();
        return 0;
    }
    if (cmd != F_SETLK) {
        va_end(args);
        return fail_errno(EINVAL);
    }
    const struct flock *lock = va_arg(args, const struct flock *);
    va_end(args);
    OVERLAPPED at;
    memset(&at, 0, sizeof at);
    at.Offset = (DWORD)LOCK_OFFSET;
    at.OffsetHigh = (DWORD)(LOCK_OFFSET >> 32);
    HANDLE h = handle_of(fd);
    // Only whole-file locks are used; they become the lock byte.
    if (!lock || lock->l_start || lock->l_len || lock->l_whence != SEEK_SET)
        return fail_errno(EINVAL);
    if (lock->l_type == F_UNLCK)
        return UnlockFileEx(h, 0, 1, 0, &at) ? 0 : fail_win();
    DWORD flags = LOCKFILE_FAIL_IMMEDIATELY;
    if (lock->l_type == F_WRLCK)
        flags |= LOCKFILE_EXCLUSIVE_LOCK;
    return LockFileEx(h, flags, 0, 1, 0, &at) ? 0 : fail_win();
}

// FileDispositionInfoEx (Windows 10 1607+), spelled out: older headers lack it.
enum {
    DISPOSITION_EX = 21,
    DISPOSITION_DELETE = 0x1,
    DISPOSITION_POSIX = 0x2, // the name goes at once, open handles stay good
    DISPOSITION_IGNORE_READONLY = 0x10
};
typedef struct {
    ULONG flags;
} DispositionEx;

// POSIX semantics where the volume has them (NTFS, Windows 10 1607+): the
// name goes at once, even while the file is open; else delete on close.
int os_unlink(const char *path)
{
    wchar_t w[WPATH];
    if (!wpath(path, w))
        return -1;
    HANDLE h = CreateFileW(w, DELETE | FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE |
                               FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS |
                               FILE_FLAG_OPEN_REPARSE_POINT,
                           NULL);
    if (h == INVALID_HANDLE_VALUE)
        return fail_win();
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileInformationByHandle(h, &info) &&
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        CloseHandle(h);
        return fail_errno(EISDIR);
    }
    DispositionEx ex = {DISPOSITION_DELETE | DISPOSITION_POSIX |
                        DISPOSITION_IGNORE_READONLY};
    BOOL ok = SetFileInformationByHandle(
        h, (FILE_INFO_BY_HANDLE_CLASS)DISPOSITION_EX, &ex, sizeof ex);
    if (!ok) {
        FILE_DISPOSITION_INFO plain = {TRUE};
        ok = SetFileInformationByHandle(h, FileDispositionInfo, &plain,
                                        sizeof plain);
    }
    DWORD error = GetLastError();
    CloseHandle(h);
    return ok ? 0 : fail_errno(win_errno(error));
}

// FileRenameInfoEx (Windows 10 1607+), spelled out like the above; the
// layout is FILE_RENAME_INFO's.
enum { RENAME_EX = 22, RENAME_REPLACE = 0x1, RENAME_POSIX = 0x2 };
typedef struct {
    DWORD flags;
    HANDLE root;
    DWORD name_bytes; // without the NUL
    wchar_t name[WPATH];
} RenameEx;

// Replaces a file others have open; they keep the old one.
static bool rename_posix(const wchar_t *from, const wchar_t *to)
{
    HANDLE h = CreateFileW(from, DELETE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE |
                               FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING,
                           FILE_FLAG_OPEN_REPARSE_POINT |
                               FILE_FLAG_WRITE_THROUGH,
                           NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    RenameEx ex;
    memset(&ex, 0, sizeof ex);
    ex.flags = RENAME_REPLACE | RENAME_POSIX;
    ex.name_bytes = (DWORD)(wcslen(to) * sizeof *to);
    wcscpy(ex.name, to);
    BOOL ok = SetFileInformationByHandle(
        h, (FILE_INFO_BY_HANDLE_CLASS)RENAME_EX, &ex, sizeof ex);
    CloseHandle(h);
    return ok;
}

int os_rename(const char *from, const char *to)
{
    wchar_t a[WPATH], b[WPATH];
    if (!wpath(from, a) || !wpath(to, b))
        return -1;
    if (MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return 0;
    DWORD error = GetLastError();
    // Denied, among other reasons, when someone has the target open.
    if (error == ERROR_ACCESS_DENIED && rename_posix(a, b))
        return 0;
    return fail_errno(win_errno(error));
}

int os_mkdir(const char *path, unsigned mode)
{
    (void)mode; // the ACL of the parent applies
    wchar_t w[WPATH];
    if (!wpath(path, w))
        return -1;
    return CreateDirectoryW(w, NULL) ? 0 : fail_win();
}

int os_rmdir(const char *path)
{
    wchar_t w[WPATH];
    if (!wpath(path, w))
        return -1;
    return RemoveDirectoryW(w) ? 0 : fail_win();
}

pid_t os_getpid(void)
{
    return (pid_t)GetCurrentProcessId();
}

char *os_getenv(const char *name)
{
    static char value[WPATH * 3];
    wchar_t wname[256], wvalue[WPATH];
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wname,
                            256) <= 0)
        return NULL;
    DWORD len = GetEnvironmentVariableW(wname, wvalue, WPATH);
    if (!len || len >= WPATH)
        return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, wvalue, -1, value, sizeof value, NULL,
                            NULL) <= 0)
        return NULL;
    return value;
}

struct os_dir {
    HANDLE find;
    bool have; // data holds an entry not yet returned
    WIN32_FIND_DATAW data;
    struct dirent entry;
};

DIR *os_opendir(const char *path)
{
    char pattern[WPATH];
    int n = snprintf(pattern, sizeof pattern, "%s/*", path);
    if (n < 0 || (size_t)n >= sizeof pattern) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    wchar_t w[WPATH];
    if (!wpath(pattern, w))
        return NULL;
    DIR *dir = malloc(sizeof *dir);
    if (!dir) {
        errno = ENOMEM;
        return NULL;
    }
    dir->find = FindFirstFileW(w, &dir->data);
    if (dir->find == INVALID_HANDLE_VALUE) {
        fail_win();
        free(dir);
        return NULL;
    }
    dir->have = true;
    return dir;
}

struct dirent *os_readdir(DIR *dir)
{
    for (;;) {
        if (!dir->have && !FindNextFileW(dir->find, &dir->data)) {
            // As readdir: NULL with errno unchanged at the end, set on error.
            DWORD error = GetLastError();
            if (error != ERROR_NO_MORE_FILES)
                errno = win_errno(error);
            return NULL;
        }
        dir->have = false;
        // A name that does not fit is skipped, never cut short.
        if (WideCharToMultiByte(CP_UTF8, 0, dir->data.cFileName, -1,
                                dir->entry.d_name, sizeof dir->entry.d_name,
                                NULL, NULL) > 0)
            return &dir->entry;
    }
}

int os_closedir(DIR *dir)
{
    BOOL ok = FindClose(dir->find);
    free(dir);
    return ok ? 0 : fail_errno(EBADF);
}

void os_main_init(int *argc, char ***argv)
{
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    int count = 0;
    wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!wide || count < 1)
        return; // keep the CRT's arguments
    size_t bytes = 0;
    for (int i = 0; i < count; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, NULL, 0, NULL,
                                    NULL);
        if (n <= 0) {
            LocalFree(wide);
            return;
        }
        bytes += (size_t)n;
    }
    // Lives as long as the process, like the CRT's own argv.
    char **list = malloc(((size_t)count + 1) * sizeof *list + bytes);
    if (!list) {
        LocalFree(wide);
        return;
    }
    char *text = (char *)(list + count + 1);
    for (int i = 0; i < count; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, text, (int)bytes,
                                    NULL, NULL);
        list[i] = text;
        text += n;
        bytes -= (size_t)n;
    }
    list[count] = NULL;
    LocalFree(wide);
    *argc = count;
    *argv = list;
}

static bool wsa_ready(void)
{
    static bool ready;
    WSADATA data;
    if (!ready && WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        errno = ENETDOWN;
        return false;
    }
    ready = true;
    return true;
}

int os_socket(int family, int type, int protocol)
{
    if (!wsa_ready())
        return -1;
    SOCKET s = WSASocketW(family, type, protocol, NULL, 0,
                          WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    return s == INVALID_SOCKET ? fail_wsa() : socket_add(s);
}

int os_bind(int fd, const struct sockaddr *addr, socklen_t len)
{
    return bind((SOCKET)(intptr_t)fd, addr, len) == 0 ? 0 : fail_wsa();
}

int os_listen(int fd, int backlog)
{
    return listen((SOCKET)(intptr_t)fd, backlog) == 0 ? 0 : fail_wsa();
}

int os_accept(int fd, struct sockaddr *addr, socklen_t *len)
{
    SOCKET s = accept((SOCKET)(intptr_t)fd, addr, len);
    return s == INVALID_SOCKET ? fail_wsa() : socket_add(s);
}

// A nonblocking connect in progress is WSAEWOULDBLOCK on Windows.
int os_connect(int fd, const struct sockaddr *addr, socklen_t len)
{
    if (connect((SOCKET)(intptr_t)fd, addr, len) == 0)
        return 0;
    int error = WSAGetLastError();
    return fail_errno(error == WSAEWOULDBLOCK ? EINPROGRESS : wsa_errno(error));
}

ssize_t os_send(int fd, const void *buf, size_t len, int flags)
{
    int n = send((SOCKET)(intptr_t)fd, buf, len > INT_MAX ? INT_MAX : (int)len,
                 flags);
    return n == SOCKET_ERROR ? fail_wsa() : n;
}

ssize_t os_recv(int fd, void *buf, size_t len, int flags)
{
    int n = recv((SOCKET)(intptr_t)fd, buf, len > INT_MAX ? INT_MAX : (int)len,
                 flags);
    return n == SOCKET_ERROR ? fail_wsa() : n;
}

int os_setsockopt(int fd, int level, int name, const void *value,
                  socklen_t len)
{
    // Windows rebinds a port held only by TIME_WAIT without it, and there
    // SO_REUSEADDR would let a second socket take a port in use. Its
    // opposite keeps other programs from doing that to us.
    if (level == SOL_SOCKET && name == SO_REUSEADDR)
        name = SO_EXCLUSIVEADDRUSE;
    return setsockopt((SOCKET)(intptr_t)fd, level, name, value, len) == 0
               ? 0
               : fail_wsa();
}

// SO_ERROR holds a WSA code; callers compare it with errno values.
int os_getsockopt(int fd, int level, int name, void *value, socklen_t *len)
{
    if (getsockopt((SOCKET)(intptr_t)fd, level, name, value, len) != 0)
        return fail_wsa();
    if (level == SOL_SOCKET && name == SO_ERROR && *len == sizeof(int) &&
        *(int *)value)
        *(int *)value = wsa_errno(*(int *)value);
    return 0;
}

int os_getsockname(int fd, struct sockaddr *addr, socklen_t *len)
{
    return getsockname((SOCKET)(intptr_t)fd, addr, len) == 0 ? 0 : fail_wsa();
}

int os_shutdown(int fd, int how)
{
    return shutdown((SOCKET)(intptr_t)fd, how) == 0 ? 0 : fail_wsa();
}

int os_getaddrinfo(const char *host, const char *service,
                   const struct addrinfo *hints, struct addrinfo **out)
{
    if (!wsa_ready())
        return EAI_FAIL;
    return getaddrinfo(host, service, hints, out);
}

// WSAPoll rejects POLLRDBAND and POLLPRI on some providers: ask for the
// normal-data events only (POLLIN covers POLLRDNORM in revents).
int os_poll(struct pollfd *fds, nfds_t count, int timeout)
{
    enum { STACK = 128 };
    short saved[STACK];
    if (count > STACK)
        return fail_errno(EINVAL);
    if (!count) {
        if (timeout > 0)
            Sleep((DWORD)timeout);
        return 0;
    }
    for (nfds_t i = 0; i < count; i++) {
        saved[i] = fds[i].events;
        fds[i].events = (short)((saved[i] & POLLIN ? POLLRDNORM : 0) |
                                (saved[i] & POLLOUT ? POLLWRNORM : 0));
    }
    int ready = WSAPoll(fds, count, timeout);
    int error = WSAGetLastError();
    for (nfds_t i = 0; i < count; i++)
        fds[i].events = saved[i];
    return ready == SOCKET_ERROR ? fail_errno(wsa_errno(error)) : ready;
}

#else
typedef int os_win_empty; // ISO C forbids an empty translation unit
#endif
