#define _POSIX_C_SOURCE 200809L
#include "net.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include "os.h"
#else
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

// test_peer MODE: a peer that lies, for test_cli.sh. It listens on
// 127.0.0.1 (port 0: the kernel picks one, printed to stderr) and answers
// every request the same wrong way:
//   wrong   200, raw, bytes that are not the block
//   type    200 with Content-Type text/plain
//   big     200, raw, Content-Length one past CF_BLOCK_MAX
//   length  200, raw, Content-Length "12abc"
//   chunked 200, raw, Transfer-Encoding: chunked
//   drop    200, raw, Content-Length 1000, 10 bytes, then hangs up
//   slow    reads the request, then says nothing and holds the connection
//   missing 404

static void send_text(int fd, const char *text)
{
    size_t len = strlen(text);
    while (len) {
        ssize_t n = send(fd, (const void *)text, len, 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
            continue; // busy wait: responses here are tiny
        if (n <= 0)
            return;
        text += n;
        len -= (size_t)n;
    }
}

// Reads until the blank line, at most 2 s.
static void read_head(int fd)
{
    char buf[8192];
    size_t have = 0;
    uint64_t deadline = cf_now_ms() + 2000;
    while (have < sizeof buf && cf_now_ms() < deadline) {
        struct pollfd p;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, 100) <= 0)
            continue;
        ssize_t n = recv(fd, buf + have, sizeof buf - have, 0);
        if (n <= 0)
            return;
        have += (size_t)n;
        for (size_t i = 3; i < have; i++)
            if (!memcmp(buf + i - 3, "\r\n\r\n", 4))
                return;
    }
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    os_main_init(&argc, &argv);
#endif
    static const char *const modes[] = {"wrong", "type",  "big",  "length",
                                        "chunked", "drop", "slow", "missing"};
    int mode = -1;
    for (int i = 0; argc == 2 && i < 8; i++)
        if (!strcmp(argv[1], modes[i]))
            mode = i;
    if (mode < 0) {
        fputs("usage: test_peer wrong|type|big|length|chunked|drop|slow|"
              "missing\n",
              stderr);
        return 2;
    }
    cf_net_init();
    unsigned port;
    const char *why;
    int listener = cf_net_listen("127.0.0.1:0", &port, &why);
    if (listener < 0) {
        fprintf(stderr, "test_peer: %s\n", why);
        return 1;
    }
    fprintf(stderr, "test_peer: listening on 127.0.0.1:%u\n", port);
    char big[256];
    snprintf(big, sizeof big,
             "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.raw\r\n"
             "Content-Length: %u\r\n\r\n",
             (unsigned)CF_BLOCK_MAX + 1);
    const char *const answers[] = {
        "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.raw\r\n"
        "Content-Length: 13\r\n\r\nnot the block",
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
        "Content-Length: 5\r\n\r\nhello",
        big,
        "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.raw\r\n"
        "Content-Length: 12abc\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.raw\r\n"
        "Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n",
        "HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.raw\r\n"
        "Content-Length: 1000\r\n\r\n0123456789",
        "",
        "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"};
    for (;;) {
        struct pollfd p;
        p.fd = listener;
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, -1) <= 0)
            continue;
        int fd = accept(listener, NULL, NULL);
        if (fd < 0)
            continue;
        read_head(fd);
        send_text(fd, answers[mode]);
        if (mode != 6)
            cf_net_close(fd); // slow holds it open, unanswered, until exit
    }
}
