#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE // AI_NUMERICSERV is hidden under strict POSIX
#endif
#include "net.h"
#include "http.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include "os.h"
#else
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

uint64_t cf_now_ms(void)
{
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

void cf_net_init(void)
{
#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN);
#endif
}

void cf_net_close(int fd)
{
    if (fd >= 0)
        close(fd);
}

static bool again(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK;
}

// HOST:PORT or [HOST]:PORT; PORT is 0 to 65535 in decimal.
static bool split(const char *addr, char *host, size_t cap, char port[6])
{
    const char *colon = strrchr(addr, ':');
    if (!colon)
        return false;
    const char *h = addr;
    size_t hl = (size_t)(colon - addr);
    if (hl && *h == '[') {
        if (hl < 3 || h[hl - 1] != ']')
            return false;
        h++;
        hl -= 2;
    } else if (memchr(h, ':', hl)) {
        return false; // an IPv6 address needs its brackets
    }
    const char *p = colon + 1;
    size_t pl = strlen(p);
    if (!hl || hl >= cap || !pl || pl > 5)
        return false;
    unsigned v = 0;
    for (size_t i = 0; i < pl; i++) {
        if (p[i] < '0' || p[i] > '9')
            return false;
        v = v * 10 + (unsigned)(p[i] - '0');
    }
    if (v > 65535)
        return false;
    memcpy(host, h, hl);
    host[hl] = 0;
    memcpy(port, p, pl + 1);
    return true;
}

bool cf_net_addr_valid(const char *addr)
{
    char host[256], port[6];
    return strlen(addr) < CF_ADDR_MAX && split(addr, host, sizeof host, port);
}

static int resolve(const char *addr, bool passive, struct addrinfo **out,
                   const char **why)
{
    char host[256], port[6];
    if (!split(addr, host, sizeof host, port)) {
        *why = "want HOST:PORT";
        return -1;
    }
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV | (passive ? AI_PASSIVE : 0);
    int e = getaddrinfo(host, port, &hints, out);
    if (e) {
        *why = gai_strerror(e);
        return -1;
    }
    return 0;
}

static int prepare(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        return -1;
    // Requests and response heads are small: Nagle's algorithm would hold
    // them back for a delayed ACK. Best effort.
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const void *)&one, sizeof one);
    return 0;
}

// 1 when fd is ready (or failed: the next call says), 0 at the deadline.
static int wait_fd(int fd, bool out, uint64_t deadline)
{
    for (;;) {
        uint64_t now = cf_now_ms();
        if (now >= deadline)
            return 0;
        uint64_t left = deadline - now;
        struct pollfd p;
        p.fd = fd;
        p.events = out ? POLLOUT : POLLIN;
        p.revents = 0;
        int n = poll(&p, 1, left > INT_MAX ? INT_MAX : (int)left);
        if (n < 0 && errno == EINTR)
            continue;
        return n < 0 ? -1 : n > 0;
    }
}

int cf_net_listen(const char *addr, unsigned *port, const char **why)
{
    struct addrinfo *list;
    if (resolve(addr, true, &list, why))
        return -1;
    int fd = -1;
    for (struct addrinfo *ai = list; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0)
            continue;
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const void *)&one,
                   sizeof one);
        // Whether [::] takes IPv4 too depends on the system: never here.
        if ((ai->ai_family != AF_INET6 ||
             !setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const void *)&one,
                         sizeof one)) &&
            !bind(fd, ai->ai_addr, (socklen_t)ai->ai_addrlen) &&
            !listen(fd, 64) && !prepare(fd))
            break;
        int error = errno;
        close(fd);
        errno = error;
        fd = -1;
    }
    freeaddrinfo(list);
    struct sockaddr_storage ss;
    socklen_t len = sizeof ss;
    if (fd >= 0 && getsockname(fd, (struct sockaddr *)&ss, &len)) {
        int error = errno;
        close(fd);
        errno = error;
        fd = -1;
    }
    if (fd < 0) {
        *why = strerror(errno);
        return -1;
    }
    if (ss.ss_family == AF_INET6)
        *port = ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
    else
        *port = ntohs(((struct sockaddr_in *)&ss)->sin_port);
    return fd;
}

// ---- server ----

typedef struct {
    int fd; // -1: a free slot
    char in[CF_HTTP_HEAD_MAX];
    size_t in_len;
    char head[1024];
    size_t head_len;
    uint8_t *body; // from the store, or NULL
    size_t body_len;
    size_t sent; // of the head, then the body
    bool writing, closing;
    bool draining; // response sent, write side shut: reading to the end
    uint64_t deadline;
} conn;

static conn conns[CF_CONN_MAX];

static const char *status_text(int status)
{
    switch (status) {
    case 200: return "OK";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 406: return "Not Acceptable";
    case 412: return "Precondition Failed";
    case 414: return "URI Too Long";
    case 431: return "Request Header Fields Too Large";
    case 505: return "HTTP Version Not Supported";
    default: return "Internal Server Error";
    }
}

static void drop(conn *c)
{
    cf_net_close(c->fd);
    free(c->body);
    c->body = NULL;
    c->fd = -1;
}

// The block r asks for into c->body. 200, or the status that says why not.
static int load(cf_store *s, conn *c, const cf_http_req *r)
{
    int err = cf_store_get(s, &r->cid, &c->body, &c->body_len);
    if (!err)
        return 200;
    if (err == CF_E_NOTFOUND)
        return r->only_if_cached ? 412 : 404;
    // The store re-hashed the block: a bad one is never sent.
    char name[CF_CID_STR_MAX];
    int error = errno;
    cf_cid_format(&r->cid, name);
    fprintf(stderr, "cidforge: serve: %s: %s\n", name,
            err == CF_E_IO ? strerror(error) : cf_strerror(err));
    return 500;
}

// The response head into c->head; returns snprintf's count.
static int format_head(conn *c, int status, const cf_http_req *r)
{
    char date[64] = "Thu, 01 Jan 1970 00:00:00 GMT";
    time_t now = time(NULL);
    struct tm *tm = gmtime(&now);
    if (tm)
        strftime(date, sizeof date, "%a, %d %b %Y %H:%M:%S GMT", tm);
    const char *close = r->keep ? "" : "Connection: close\r\n";
    const char *text = status_text(status);
    if (status != 200 && status != 304)
        return snprintf(c->head, sizeof c->head,
                        "HTTP/1.1 %d %s\r\n"
                        "Date: %s\r\n"
                        "Content-Type: text/plain; charset=utf-8\r\n"
                        "Content-Length: %lu\r\n"
                        "X-Content-Type-Options: nosniff\r\n"
                        "%s%s\r\n%s%s",
                        status, text, date, (unsigned long)strlen(text) + 1,
                        status == 405 ? "Allow: GET, HEAD\r\n" : "", close,
                        r->head ? "" : text, r->head ? "" : "\n");
    char name[CF_CID_STR_MAX] = "bafkqaaa";
    if (!r->probe)
        cf_cid_format(&r->cid, name);
    if (status == 304)
        return snprintf(c->head, sizeof c->head,
                        "HTTP/1.1 304 Not Modified\r\n"
                        "Date: %s\r\n"
                        "Cache-Control: public, max-age=29030400, immutable\r\n"
                        "Etag: \"%s.raw\"\r\n"
                        "Vary: Accept\r\n"
                        "%s\r\n",
                        date, name, close);
    return snprintf(c->head, sizeof c->head,
                    "HTTP/1.1 200 OK\r\n"
                    "Date: %s\r\n"
                    "Content-Type: application/vnd.ipld.raw\r\n"
                    "Content-Length: %lu\r\n"
                    "Content-Disposition: attachment; filename=\"%s.bin\"\r\n"
                    "Cache-Control: public, max-age=29030400, immutable\r\n"
                    "Etag: \"%s.raw\"\r\n"
                    "Vary: Accept\r\n"
                    "X-Content-Type-Options: nosniff\r\n"
                    "%s\r\n",
                    date, (unsigned long)c->body_len, name, name, close);
}

static void respond(cf_store *s, conn *c, int status, const cf_http_req *r)
{
    c->body = NULL;
    c->body_len = 0;
    if (status == 200 && !r->probe)
        status = load(s, c, r);
    if (status == 200 && r->not_modified)
        status = 304;
    int n = format_head(c, status, r);
    if (status != 200 || r->head) {
        free(c->body);
        c->body = NULL;
        c->body_len = 0;
    }
    c->head_len = n > 0 && (size_t)n < sizeof c->head ? (size_t)n : 0;
    c->sent = 0;
    c->writing = true;
    // The response's own time, from now: not what the request left, and
    // not counting the disk read above.
    c->deadline = cf_now_ms() + CF_SERVE_TIMEOUT_MS;
    c->closing = !r->keep || !c->head_len;
}

// Answers a request once its head is whole.
static void advance(cf_store *s, conn *c)
{
    cf_http_req r;
    size_t used;
    int status = cf_http_request(&r, c->in, c->in_len, &used);
    if (!status)
        return;
    respond(s, c, status, &r);
    // Bytes of a pipelined next request wait for the end of this response.
    memmove(c->in, c->in + used, c->in_len - used);
    c->in_len -= used;
}

static void take(cf_store *s, conn *c)
{
    // Never full: at the limit the parser answers 414 or 431.
    size_t at = c->draining ? 0 : c->in_len;
    ssize_t n = recv(c->fd, c->in + at, sizeof c->in - at, 0);
    if (n < 0 && (errno == EINTR || again()))
        return;
    if (n <= 0) {
        drop(c);
        return;
    }
    if (c->draining)
        return;
    c->in_len += (size_t)n;
    advance(s, c);
}

static void flush(cf_store *s, conn *c)
{
    for (;;) {
        const uint8_t *p;
        size_t left;
        if (c->sent < c->head_len) {
            p = (const uint8_t *)c->head + c->sent;
            left = c->head_len - c->sent;
        } else if (c->sent - c->head_len < c->body_len) {
            p = c->body + (c->sent - c->head_len);
            left = c->body_len - (c->sent - c->head_len);
        } else {
            break;
        }
        ssize_t n = send(c->fd, (const void *)p, left, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && again())
            return;
        if (n <= 0) {
            drop(c);
            return;
        }
        c->sent += (size_t)n;
        // A reader that takes bytes keeps its connection; a stalled one
        // loses it after the timeout.
        c->deadline = cf_now_ms() + CF_SERVE_TIMEOUT_MS;
    }
    free(c->body);
    c->body = NULL;
    if (c->closing) {
        // A close with unread input sends a reset, which can destroy the
        // response before the client reads it: shut the write side, then
        // read and discard until the client closes or the time is up.
        shutdown(c->fd, SHUT_WR);
        c->writing = false;
        c->draining = true;
        c->deadline = cf_now_ms() + CF_DRAIN_MS;
        return;
    }
    c->writing = false;
    c->deadline = cf_now_ms() + CF_SERVE_TIMEOUT_MS;
    advance(s, c);
}

// When accept may next be tried: out of descriptors, the pending
// connection stays queued and the listener readable, so polling it would
// spin until a descriptor frees.
static uint64_t accept_after;

static void accept_all(int listener)
{
    for (size_t i = 0; i < CF_CONN_MAX; i++) {
        if (conns[i].fd >= 0)
            continue;
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) {
            if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS ||
                errno == ENOMEM)
                accept_after = cf_now_ms() + CF_ACCEPT_PAUSE_MS;
            return; // else none left, or an aborted one: the next poll says
        }
        if (prepare(fd)) {
            close(fd);
            continue;
        }
        conn *c = &conns[i];
        c->fd = fd;
        c->in_len = 0;
        c->body = NULL;
        c->writing = c->closing = c->draining = false;
        // The whole request head must arrive within the timeout.
        c->deadline = cf_now_ms() + CF_SERVE_TIMEOUT_MS;
    }
}

// One ready connection. Its deadline is checked again: serving the others
// in the same batch may have taken past it.
static void serve_conn(cf_store *s, conn *c)
{
    if (cf_now_ms() >= c->deadline)
        drop(c);
    else if (c->writing)
        flush(s, c);
    else
        take(s, c);
}

// One poll and what it found ready.
static int serve_once(cf_store *s, int listener)
{
    struct pollfd fds[CF_CONN_MAX + 1];
    size_t slot[CF_CONN_MAX + 1];
    uint64_t now = cf_now_ms(), next = UINT64_MAX;
    nfds_t n = 0;
    for (size_t i = 0; i < CF_CONN_MAX; i++) {
        conn *c = &conns[i];
        if (c->fd < 0)
            continue;
        if (now >= c->deadline) {
            drop(c);
            continue;
        }
        if (c->deadline < next)
            next = c->deadline;
        fds[n].fd = c->fd;
        fds[n].events = c->writing ? POLLOUT : POLLIN;
        fds[n].revents = 0;
        slot[n++] = i;
    }
    // At the limit, or after accept ran out of descriptors, the listener
    // is not polled: new connections wait in the kernel's backlog.
    if (n < CF_CONN_MAX && now >= accept_after) {
        fds[n].fd = listener;
        fds[n].events = POLLIN;
        fds[n].revents = 0;
        slot[n++] = CF_CONN_MAX;
    } else if (n < CF_CONN_MAX && accept_after < next) {
        next = accept_after;
    }
    uint64_t wait = next == UINT64_MAX ? 0 : next - now;
    int timeout = next == UINT64_MAX ? -1
                  : wait > INT_MAX   ? INT_MAX
                                     : (int)wait;
    int ready = poll(fds, n, timeout);
    if (ready < 0)
        return errno == EINTR ? CF_OK : CF_E_IO;
    for (nfds_t k = 0; k < n; k++) {
        if (!fds[k].revents)
            continue;
        if (slot[k] == CF_CONN_MAX)
            accept_all(listener);
        else
            serve_conn(s, &conns[slot[k]]);
    }
    return CF_OK;
}

int cf_serve(cf_store *s, int listener)
{
    for (size_t i = 0; i < CF_CONN_MAX; i++)
        conns[i].fd = -1;
    int err;
    while (!(err = serve_once(s, listener)))
        ;
    int error = errno;
    for (size_t i = 0; i < CF_CONN_MAX; i++)
        if (conns[i].fd >= 0)
            drop(&conns[i]);
    errno = error;
    return err;
}

// ---- client ----

// A connected socket to one of the addresses in list, tried in order. Each
// gets an equal share of the time left: one that never answers must not use
// up the time of the next.
static int dial_any(const struct addrinfo *list, uint64_t deadline,
                    const char **why)
{
    unsigned left = 0;
    for (const struct addrinfo *ai = list; ai; ai = ai->ai_next)
        left++;
    *why = "no address";
    for (const struct addrinfo *ai = list; ai; ai = ai->ai_next, left--) {
        int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            *why = strerror(errno);
            continue;
        }
        if (!prepare(fd)) {
            if (!connect(fd, ai->ai_addr, (socklen_t)ai->ai_addrlen))
                return fd;
            if (errno == EINPROGRESS) {
                uint64_t now = cf_now_ms(), until = deadline;
                if (now < deadline)
                    until = now + (deadline - now) / left;
                int w = wait_fd(fd, true, until), err = 0;
                socklen_t len = sizeof err;
                if (w > 0 && !getsockopt(fd, SOL_SOCKET, SO_ERROR,
                                         (void *)&err, &len) && !err)
                    return fd;
                *why = !w ? "timed out" : strerror(w < 0 || !err ? errno : err);
            } else {
                *why = strerror(errno);
            }
        } else {
            *why = strerror(errno);
        }
        close(fd);
    }
    return -1;
}

static int dial(const char *addr, uint64_t deadline, const char **why)
{
    struct addrinfo *list;
    if (resolve(addr, false, &list, why))
        return -1;
    int fd = dial_any(list, deadline, why);
    freeaddrinfo(list);
    return fd;
}

// Up to len bytes; 0 at end of stream, -1 on error or at the deadline.
static ssize_t recv_some(int fd, void *buf, size_t len, uint64_t deadline,
                         const char **why)
{
    for (;;) {
        // Checked before every call, not only when one would block: a peer
        // that always has a little data ready must not outlast the deadline.
        if (cf_now_ms() >= deadline) {
            *why = "timed out";
            return -1;
        }
        ssize_t n = recv(fd, buf, len, 0);
        if (n >= 0)
            return n;
        if (errno == EINTR)
            continue;
        if (!again()) {
            *why = strerror(errno);
            return -1;
        }
        int w = wait_fd(fd, false, deadline);
        if (w <= 0) {
            *why = w ? strerror(errno) : "timed out";
            return -1;
        }
    }
}

static int send_all(int fd, const char *p, size_t len, uint64_t deadline,
                    const char **why)
{
    while (len) {
        if (cf_now_ms() >= deadline) {
            *why = "timed out";
            return CF_E_NET;
        }
        ssize_t n = send(fd, (const void *)p, len, 0);
        if (n > 0) {
            p += n;
            len -= (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && again()) {
            int w = wait_fd(fd, true, deadline);
            if (w > 0)
                continue;
            *why = w ? strerror(errno) : "timed out";
            return CF_E_NET;
        }
        *why = n ? strerror(errno) : "connection closed";
        return CF_E_NET;
    }
    return CF_OK;
}

// A whole response head into head; *have counts the bytes read, which may
// run into the body, *used those of the head.
static int read_head(int fd, char head[CF_HTTP_HEAD_MAX], size_t *have,
                     size_t *used, cf_http_resp *r, uint64_t deadline,
                     const char **why)
{
    *have = 0;
    for (;;) {
        if (cf_http_response(r, head, *have, used)) {
            *why = r->why;
            return CF_E_HTTP;
        }
        if (*used)
            return CF_OK;
        ssize_t n = recv_some(fd, head + *have, CF_HTTP_HEAD_MAX - *have,
                              deadline, why);
        if (n < 0)
            return CF_E_NET;
        if (!n) {
            *why = *have ? "connection closed in the response head"
                         : "connection closed";
            return CF_E_NET;
        }
        *have += (size_t)n;
    }
}

// Whether the head announces one raw block of a size we take.
static int check_head(const cf_http_resp *r, const char **why)
{
    static char msg[160];
    if (r->status == 404) {
        *why = "404 Not Found";
        return CF_E_NOTFOUND;
    }
    if (r->status != 200) {
        snprintf(msg, sizeof msg, "HTTP status %u", r->status);
        *why = msg;
        return CF_E_HTTP;
    }
    *why = r->coded ? "Transfer-Encoding is not supported, want Content-Length"
           : !r->has_length ? "no Content-Length"
           : !r->raw ? "Content-Type is not application/vnd.ipld.raw"
                     : NULL;
    if (*why)
        return CF_E_HTTP;
    if (r->length > CF_BLOCK_MAX) {
        snprintf(msg, sizeof msg, "Content-Length %llu is over %u",
                 (unsigned long long)r->length, (unsigned)CF_BLOCK_MAX);
        *why = msg;
        return CF_E_TOOBIG;
    }
    return CF_OK;
}

// The rest of a body of len bytes, of which buf already holds at.
static int read_body(int fd, uint8_t *buf, size_t at, size_t len,
                     uint64_t deadline, const char **why)
{
    static char msg[160];
    while (at < len) {
        ssize_t n = recv_some(fd, buf + at, len - at, deadline, why);
        if (n < 0)
            return CF_E_NET;
        if (!n) {
            snprintf(msg, sizeof msg,
                     "connection closed after %lu of %lu body bytes",
                     (unsigned long)at, (unsigned long)len);
            *why = msg;
            return CF_E_NET;
        }
        at += (size_t)n;
    }
    return CF_OK;
}

// One request and its response on p->fd; the body goes to f->buf. *any is
// set once a response byte has arrived.
static int exchange(cf_fetch *f, cf_peer *p, const char *req, size_t req_len,
                    uint64_t deadline, size_t *len, bool *any,
                    const char **why)
{
    static char head[CF_HTTP_HEAD_MAX];
    size_t have, used;
    cf_http_resp r;
    *any = false;
    int err = send_all(p->fd, req, req_len, deadline, why);
    if (err)
        return err;
    err = read_head(p->fd, head, &have, &used, &r, deadline, why);
    *any = have > 0;
    if (err || (err = check_head(&r, why)))
        return err;
    *len = (size_t)r.length;
    size_t at = have - used;
    if (at > *len) {
        *why = "bytes past the body";
        return CF_E_HTTP;
    }
    memcpy(f->buf, head + used, at);
    if ((err = read_body(p->fd, f->buf, at, *len, deadline, why)))
        return err;
    if (!r.keep) {
        cf_net_close(p->fd);
        p->fd = -1;
    }
    return CF_OK;
}

static int fault(cf_fetch *f, cf_peer *p, const cf_cid *cid, int err,
                 const char *why)
{
    // The connection may hold the rest of a response: never reused.
    cf_net_close(p->fd);
    p->fd = -1;
    // A peer that sent a wrong block or broke the protocol is not asked
    // again; one that failed on the network is, up to three times in a row.
    // A 404 is a working exchange: it ends a run of network failures.
    if (err == CF_E_NOTFOUND)
        p->faults = 0;
    else if (err == CF_E_NET ? ++p->faults >= 3 : true)
        p->down = true;
    if (f->report)
        f->report(f->report_ctx, p, cid, why);
    return err;
}

// cid from one peer into f->buf, checked against its hash.
static int ask(cf_fetch *f, cf_peer *p, const cf_cid *cid, size_t *len)
{
    static char msg[200];
    char name[CF_CID_STR_MAX], req[CF_ADDR_MAX + 160];
    const char *why = "";
    cf_cid_format(cid, name);
    int n = snprintf(req, sizeof req,
                     "GET /ipfs/%s?format=raw HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "Accept: application/vnd.ipld.raw\r\n"
                     "User-Agent: cidforge\r\n"
                     "\r\n",
                     name, p->addr);
    if (n < 0 || (size_t)n >= sizeof req)
        return fault(f, p, cid, CF_E_NET, "address too long");
    bool any;
    int err;
    for (int round = 0;; round++) {
        // The connect and the response each get the whole timeout.
        bool reused = p->fd >= 0;
        if (!reused) {
            p->fd = dial(p->addr, cf_now_ms() + (uint64_t)f->timeout_ms, &why);
            if (p->fd < 0) {
                snprintf(msg, sizeof msg, "connect: %s", why);
                return fault(f, p, cid, CF_E_NET, msg);
            }
        }
        uint64_t deadline = cf_now_ms() + (uint64_t)f->timeout_ms;
        err = exchange(f, p, req, (size_t)n, deadline, len, &any, &why);
        // A kept connection the peer closed while idle fails before any
        // byte of a response: one retry on a new connection.
        if (err == CF_E_NET && reused && !any && !round) {
            cf_net_close(p->fd);
            p->fd = -1;
            continue;
        }
        break;
    }
    if (err)
        return fault(f, p, cid, err, why);
    cf_cid have;
    cf_cid_of(&have, cid->codec, f->buf, *len);
    if (!cf_cid_equal(&have, cid))
        return fault(f, p, cid, CF_E_CORRUPT, "bytes do not hash to the CID");
    p->faults = 0;
    return CF_OK;
}

static int rank(int err)
{
    return err == CF_E_CORRUPT ? 3 : err == CF_E_NOTFOUND ? 2 : 1;
}

int cf_fetch_block(void *ctx, const cf_cid *cid)
{
    cf_fetch *f = ctx;
    int worst = CF_OK;
    for (size_t i = 0; i < f->npeers; i++) {
        cf_peer *p = &f->peers[i];
        if (p->down)
            continue;
        size_t len;
        int err = ask(f, p, cid, &len);
        if (!err) {
            // Checked by ask, and again by the store.
            err = cf_store_put(f->store, cid, f->buf, len);
            if (!err) {
                f->fetched++;
                f->bytes += len;
            }
            return err;
        }
        if (!worst || rank(err) > rank(worst))
            worst = err;
    }
    return worst ? worst : CF_E_NET; // every peer is down
}
