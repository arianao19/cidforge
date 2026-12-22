#ifndef CF_OS_H
#define CF_OS_H

// Native Windows (mingw-w64): the POSIX calls cidforge makes, mapped to
// Win32 and Winsock in os_win.c. Include it last, after every system header: it renames
// POSIX functions with macros. POSIX builds never include it.
//
// A descriptor is the low 32 bits of a kernel HANDLE or SOCKET: Windows keeps
// handles within 32 bits and never negative. 0, 1 and 2 stand for the standard handles.
// Paths are UTF-8.
#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#error "needs _WIN32_WINNT >= 0x0600 (Windows Vista): WSAPoll"
#endif

#ifndef S_IFMT
#define S_IFMT 0170000
#endif
#ifndef S_IFDIR
#define S_IFDIR 0040000
#endif
#ifndef S_IFREG
#define S_IFREG 0100000
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#endif
#ifndef S_IFLNK
#define S_IFLNK 0120000 // any reparse point: symlink, junction, mount point
#endif
#ifndef S_ISLNK
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)
#endif
// open: fail with ELOOP on a reparse point instead of following it.
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0x200000
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x100000 // sockets only, through fcntl
#endif

struct os_stat {
    unsigned st_mode;
    int64_t st_size;
};
#ifndef OS_IMPL
#undef stat
#undef fstat
#undef lstat
#define stat os_stat
#define fstat(...) os_fstat(__VA_ARGS__)
#define lstat(...) os_lstat(__VA_ARGS__)
#endif
int os_stat(const char *path, struct os_stat *st);
int os_fstat(int fd, struct os_stat *st);
int os_lstat(const char *path, struct os_stat *st);

#ifndef STDIN_FILENO
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#endif
#ifndef SEEK_SET
#define SEEK_SET 0
#endif

enum { F_GETFL = 3, F_SETFL = 4, F_SETLK = 6 };
enum { F_RDLCK = 1, F_UNLCK = 2, F_WRLCK = 3 };
struct flock {
    short l_type, l_whence;
    off_t l_start, l_len;
    pid_t l_pid;
};

// Directory listing: d_name only, as UTF-8.
typedef struct os_dir DIR;
struct dirent {
    char d_name[1024];
};

#ifndef OS_IMPL
#define open(...) os_open(__VA_ARGS__)
#define close(...) os_close(__VA_ARGS__)
#define read(...) os_read(__VA_ARGS__)
#define write(...) os_write(__VA_ARGS__)
#define fsync(...) os_fsync(__VA_ARGS__)
#define fcntl(...) os_fcntl(__VA_ARGS__)
#define unlink(...) os_unlink(__VA_ARGS__)
#define rename(...) os_rename(__VA_ARGS__)
#define mkdir(...) os_mkdir(__VA_ARGS__)
#define rmdir(...) os_rmdir(__VA_ARGS__)
#define getpid() os_getpid()
#define getenv(...) os_getenv(__VA_ARGS__)
#define opendir(...) os_opendir(__VA_ARGS__)
#define readdir(...) os_readdir(__VA_ARGS__)
#define closedir(...) os_closedir(__VA_ARGS__)
#endif

int os_open(const char *path, int flags, ...);
int os_close(int fd);
ssize_t os_read(int fd, void *buf, size_t len);
ssize_t os_write(int fd, const void *buf, size_t len);
int os_fsync(int fd);
// F_SETLK with whole-file locks; F_GETFL and F_SETFL with O_NONBLOCK on
// sockets.
int os_fcntl(int fd, int cmd, ...);
int os_unlink(const char *path);
// Write-through: the rename is on disk when this returns, which on POSIX
// takes an fsync of the directory.
int os_rename(const char *from, const char *to);
int os_mkdir(const char *path, unsigned mode);
int os_rmdir(const char *path);
pid_t os_getpid(void);
// UTF-8 value, or NULL. Valid until the next call.
char *os_getenv(const char *name);
DIR *os_opendir(const char *path);
struct dirent *os_readdir(DIR *dir);
int os_closedir(DIR *dir);

typedef ULONG nfds_t;
#ifndef SHUT_WR
#define SHUT_WR SD_SEND
#endif

// Winsock reports errors through WSAGetLastError; these set errno instead.
#ifndef OS_IMPL
#undef getaddrinfo
#define socket(...) os_socket(__VA_ARGS__)
#define bind(...) os_bind(__VA_ARGS__)
#define listen(...) os_listen(__VA_ARGS__)
#define accept(...) os_accept(__VA_ARGS__)
#define connect(...) os_connect(__VA_ARGS__)
#define send(...) os_send(__VA_ARGS__)
#define recv(...) os_recv(__VA_ARGS__)
#define setsockopt(...) os_setsockopt(__VA_ARGS__)
#define getsockopt(...) os_getsockopt(__VA_ARGS__)
#define getsockname(...) os_getsockname(__VA_ARGS__)
#define shutdown(...) os_shutdown(__VA_ARGS__)
#define getaddrinfo(...) os_getaddrinfo(__VA_ARGS__)
#define poll(...) os_poll(__VA_ARGS__)
#endif

int os_socket(int family, int type, int protocol);
int os_bind(int fd, const struct sockaddr *addr, socklen_t len);
int os_listen(int fd, int backlog);
int os_accept(int fd, struct sockaddr *addr, socklen_t *len);
int os_connect(int fd, const struct sockaddr *addr, socklen_t len);
ssize_t os_send(int fd, const void *buf, size_t len, int flags);
ssize_t os_recv(int fd, void *buf, size_t len, int flags);
int os_setsockopt(int fd, int level, int name, const void *value,
                  socklen_t len);
int os_getsockopt(int fd, int level, int name, void *value, socklen_t *len);
int os_getsockname(int fd, struct sockaddr *addr, socklen_t *len);
int os_shutdown(int fd, int how);
int os_getaddrinfo(const char *host, const char *service,
                   const struct addrinfo *hints, struct addrinfo **out);
// Sockets only.
int os_poll(struct pollfd *fds, nfds_t count, int timeout);

// Windows only, no POSIX name.
// argv as UTF-8 (the CRT passes the ANSI code page); stdin, stdout and
// stderr in binary mode. Call first in main.
void os_main_init(int *argc, char ***argv);

#endif
#endif
