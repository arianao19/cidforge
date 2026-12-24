// The server's and client's internals, which need a clock or a socket in a
// given state: net.c is included, so its static functions are in reach.
#include "net.c"

#undef NDEBUG // checks have side effects: never compile them out
#include <assert.h>
#ifndef _WIN32
#include <sys/resource.h>
#endif

// A connected TCP pair on loopback.
static void tcp_pair(int *a, int *b)
{
    unsigned port;
    const char *why;
    int l = cf_net_listen("127.0.0.1:0", &port, &why);
    assert(l >= 0);
    char addr[32];
    snprintf(addr, sizeof addr, "127.0.0.1:%u", port);
    *a = dial(addr, cf_now_ms() + 5000, &why);
    assert(*a >= 0);
    assert(wait_fd(l, false, cf_now_ms() + 5000) == 1);
    *b = accept(l, NULL, NULL);
    assert(*b >= 0);
    cf_net_close(l);
}

// A response gets the full timeout from when it is ready, not what was left
// of the request's.
static void respond_deadline(void)
{
    static conn c;
    memset(&c, 0, sizeof c);
    c.fd = -1;
    cf_http_req r;
    memset(&r, 0, sizeof r);
    respond(NULL, &c, 404, &r);
    assert(c.deadline + 1000 >= cf_now_ms() + CF_SERVE_TIMEOUT_MS);
}

// A 404 is a working exchange: it ends a run of network failures.
static void fault_count(void)
{
    cf_fetch f;
    memset(&f, 0, sizeof f);
    cf_cid cid;
    memset(&cid, 0, sizeof cid);
    cf_peer p = {"127.0.0.1:1", -1, 2, false};
    fault(&f, &p, &cid, CF_E_NOTFOUND, "404");
    assert(!p.down && p.faults == 0);
    for (int i = 0; i < 2; i++)
        fault(&f, &p, &cid, CF_E_NET, "timed out");
    assert(!p.down);
    fault(&f, &p, &cid, CF_E_NET, "timed out");
    assert(p.down);
    p.down = false;
    p.faults = 0;
    fault(&f, &p, &cid, CF_E_CORRUPT, "wrong bytes");
    assert(p.down);
}

// The deadline holds even when data is always there: a peer that keeps
// sending must not stretch a response past the timeout.
static void client_deadline(void)
{
    int a, b;
    tcp_pair(&a, &b);
    assert(send(b, "0123456789", 10, 0) == 10);
    assert(wait_fd(a, false, cf_now_ms() + 5000) == 1);
    char buf[100];
    const char *why = "";
    assert(recv_some(a, buf, sizeof buf, cf_now_ms() - 1, &why) == -1);
    assert(!strcmp(why, "timed out"));
    assert(send_all(a, "x", 1, cf_now_ms() - 1, &why) == CF_E_NET);
    assert(!strcmp(why, "timed out"));
    cf_net_close(a);
    cf_net_close(b);
}

// An address that never answers leaves time for the next one. 192.0.2.1 is
// reserved for documentation (RFC 5737): where the network refuses it at
// once, this passes without waiting.
static void dial_next_address(void)
{
    unsigned port;
    const char *why = "";
    int l = cf_net_listen("127.0.0.1:0", &port, &why);
    assert(l >= 0);
    static const uint32_t hosts[2] = {0xc0000201, 0x7f000001};
    struct sockaddr_in sin[2];
    struct addrinfo ai[2];
    memset(sin, 0, sizeof sin);
    memset(ai, 0, sizeof ai);
    for (int i = 0; i < 2; i++) {
        sin[i].sin_family = AF_INET;
        sin[i].sin_port = htons((unsigned short)port);
        sin[i].sin_addr.s_addr = htonl(hosts[i]);
        ai[i].ai_family = AF_INET;
        ai[i].ai_socktype = SOCK_STREAM;
        ai[i].ai_addr = (struct sockaddr *)&sin[i];
        ai[i].ai_addrlen = sizeof sin[i];
    }
    ai[0].ai_next = &ai[1];
    int fd = dial_any(ai, cf_now_ms() + 1000, &why);
    assert(fd >= 0);
    cf_net_close(fd);
    cf_net_close(l);
}

// A connection whose deadline passed while others in the same batch were
// served is dropped, not served.
static void expired_dropped(void)
{
    int a, b;
    tcp_pair(&a, &b);
    assert(send(a, "GET", 3, 0) == 3);
    assert(wait_fd(b, false, cf_now_ms() + 5000) == 1);
    conn *c = &conns[0];
    memset(c, 0, sizeof *c);
    c->fd = b;
    c->deadline = cf_now_ms() - 1;
    serve_conn(NULL, c);
    assert(c->fd == -1 && c->in_len == 0);
    cf_net_close(a);
}

// Out of descriptors with a connection pending, the listener stays
// readable: the loop must pause it, not spin on accept.
static void accept_pause(void)
{
#ifdef _WIN32
    puts("test_net: descriptor limit check skipped on Windows");
#else
    unsigned port;
    const char *why;
    int l = cf_net_listen("127.0.0.1:0", &port, &why);
    assert(l >= 0);
    char addr[32];
    snprintf(addr, sizeof addr, "127.0.0.1:%u", port);
    int a = dial(addr, cf_now_ms() + 5000, &why);
    assert(a >= 0);
    for (size_t i = 0; i < CF_CONN_MAX; i++)
        conns[i].fd = -1;
    // An idle connection whose deadline bounds every poll: some systems
    // drop the pending connection when accept fails, and then nothing else
    // would wake the loop.
    int x, y;
    tcp_pair(&x, &y);
    conn *idle = &conns[1];
    memset(idle, 0, sizeof *idle);
    idle->fd = y;
    idle->deadline = cf_now_ms() + 400;
    struct rlimit old, low;
    assert(!getrlimit(RLIMIT_NOFILE, &old));
    int next = dup(0); // the lowest free descriptor
    assert(next >= 0);
    close(next);
    low = old;
    low.rlim_cur = (rlim_t)next;
    assert(!setrlimit(RLIMIT_NOFILE, &low));
    unsigned rounds = 0;
    uint64_t end = cf_now_ms() + 300;
    while (cf_now_ms() < end && rounds < 100000) {
        assert(serve_once(NULL, l) == CF_OK);
        rounds++;
    }
    assert(!setrlimit(RLIMIT_NOFILE, &old));
    assert(rounds < 50);
    // With descriptors back, a new connection is taken.
    cf_net_close(a);
    a = dial(addr, cf_now_ms() + 5000, &why);
    assert(a >= 0);
    end = cf_now_ms() + 2000;
    while (conns[0].fd < 0 && cf_now_ms() < end)
        assert(serve_once(NULL, l) == CF_OK);
    assert(conns[0].fd >= 0);
    drop(&conns[0]);
    if (idle->fd >= 0)
        drop(idle);
    cf_net_close(x);
    cf_net_close(a);
    cf_net_close(l);
#endif
}

// Nobody else can bind a port we listen on, even by asking to share it.
static void port_exclusive(void)
{
    unsigned port;
    const char *why;
    int l = cf_net_listen("127.0.0.1:0", &port, &why);
    assert(l >= 0);
    int thief = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    assert(thief >= 0);
    // In parentheses: the system's own call, not the macro of os.h.
    assert(!(setsockopt)(thief, SOL_SOCKET, SO_REUSEADDR, (const void *)&one,
                         sizeof one));
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof sin);
    sin.sin_family = AF_INET;
    sin.sin_port = htons((unsigned short)port);
    sin.sin_addr.s_addr = htonl(0x7f000001); // 127.0.0.1
    assert(bind(thief, (struct sockaddr *)&sin, sizeof sin) < 0);
    cf_net_close(thief);
    cf_net_close(l);
}

// An IPv6 listener takes IPv6 only, whatever the system's default.
static void v6_only(void)
{
    unsigned port;
    const char *why;
    int l = cf_net_listen("[::]:0", &port, &why);
    if (l < 0) {
        printf("test_net: no IPv6 (%s): its check skipped\n", why);
        return;
    }
    int on = 0;
    socklen_t len = sizeof on;
    assert(!getsockopt(l, IPPROTO_IPV6, IPV6_V6ONLY, (void *)&on, &len));
    assert(on);
    cf_net_close(l);
}

int main(void)
{
    cf_net_init();
    port_exclusive();
    v6_only();
    respond_deadline();
    fault_count();
    client_deadline();
    dial_next_address();
    expired_dropped();
    accept_pause();
    puts("test_net: ok");
    return 0;
}
