#include "http.h"

#undef NDEBUG // checks have side effects: never compile them out
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The request and response head parsers, by hand and fuzzed. Each input
// sits in a buffer of its exact size, so an over-read shows under ASan.
// Usage: test_http [iterations] [seed]

static const char cid[] =
    "bafkreigpvygueshxcqxxwf7ye3gxuumsqdrrev3wsduvpaynepopgwr774";

static int req(const char *text, cf_http_req *r, size_t *used)
{
    size_t len = strlen(text);
    char *p = malloc(len ? len : 1);
    assert(p);
    memcpy(p, text, len);
    int status = cf_http_request(r, p, len, used);
    free(p);
    return status;
}

static int req_status(const char *text)
{
    cf_http_req r;
    size_t used;
    return req(text, &r, &used);
}

static char buf[3 * CF_HTTP_HEAD_MAX];

// "GET /ipfs/CID?format=raw HTTP/1.1\r\nHost: h\r\n" then extra and the
// blank line.
static const char *get(const char *extra)
{
    snprintf(buf, sizeof buf,
             "GET /ipfs/%s?format=raw HTTP/1.1\r\nHost: h\r\n%s\r\n", cid,
             extra);
    return buf;
}

static void requests(void)
{
    cf_http_req r;
    size_t used;
    const char *ok = get("");
    assert(req(ok, &r, &used) == 200);
    assert(used == strlen(ok) && r.keep && !r.head && !r.probe);
    cf_cid want;
    assert(!cf_cid_parse(&want, cid) && cf_cid_equal(&r.cid, &want));
    // Every prefix is incomplete.
    for (size_t n = 0; n < strlen(ok); n++) {
        char *p = malloc(n ? n : 1);
        memcpy(p, ok, n);
        assert(cf_http_request(&r, p, n, &used) == 0 && !used);
        free(p);
    }
    // Pipelined: the first request only.
    char two[2048];
    size_t one = strlen(ok);
    assert(2 * one < sizeof two);
    memcpy(two, ok, one);
    memcpy(two + one, ok, one + 1);
    assert(req(two, &r, &used) == 200 && used == strlen(ok));

    // Accept instead of format; lists, parameters and case.
    char t[4096];
    snprintf(t, sizeof t,
             "GET /ipfs/%s HTTP/1.1\r\nHost: h\r\nAccept: %s\r\n\r\n", cid,
             "text/html, Application/VND.IPLD.RAW;q=0.9");
    assert(req_status(t) == 200);
    snprintf(t, sizeof t, "GET /ipfs/%s HTTP/1.1\r\nHost: h\r\n\r\n", cid);
    assert(req_status(t) == 406);
    snprintf(t, sizeof t,
             "GET /ipfs/%s HTTP/1.1\r\nHost: h\r\nAccept: */*\r\n\r\n", cid);
    assert(req_status(t) == 406);
    snprintf(t, sizeof t, "GET /ipfs/%s?format=car HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 400);
    snprintf(t, sizeof t,
             "GET /ipfs/%s?filename=x&format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 200);
    // A later format wins, as the last value of a repeated parameter.
    snprintf(t, sizeof t,
             "GET /ipfs/%s?format=raw&format=car HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 400);

    // Methods.
    snprintf(t, sizeof t, "HEAD /ipfs/%s?format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req(t, &r, &used) == 200 && r.head);
    snprintf(t, sizeof t, "POST /ipfs/%s?format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 405);
    snprintf(t, sizeof t, "get /ipfs/%s?format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 405);

    // Paths.
    assert(req_status("GET /ipns/x?format=raw HTTP/1.1\r\nHost: h\r\n\r\n") ==
           404);
    assert(req_status("GET / HTTP/1.1\r\nHost: h\r\n\r\n") == 404);
    assert(req_status("GET /ipfs/?format=raw HTTP/1.1\r\nHost: h\r\n\r\n") ==
           400);
    assert(req_status("GET /ipfs/bafybad?format=raw HTTP/1.1\r\nHost: h\r\n"
                      "\r\n") == 400);
    snprintf(t, sizeof t, "GET /ipfs/%s/a?format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 400);
    snprintf(t, sizeof t, "GET /ipfs/%s/?format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 400);
    snprintf(t, sizeof t,
             "GET http://h/ipfs/%s?format=raw HTTP/1.1\r\nHost: h\r\n\r\n", cid);
    assert(req_status(t) == 404);
    assert(req(get(""), &r, &used) == 200);
    assert(req("GET /ipfs/bafkqaaa?format=raw HTTP/1.1\r\nHost: h\r\n\r\n", &r,
               &used) == 200 &&
           r.probe);
    assert(req("GET /ipfs/QmVkrjoC6GKcyTTjtnVsCshp8VF9KHHzW71RtwVD2E3sxt"
               "?format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
               &r, &used) == 200 &&
           r.cid.version == 0);

    // Versions and the request line.
    snprintf(t, sizeof t, "GET /ipfs/%s?format=raw HTTP/1.0\r\n\r\n", cid);
    assert(req(t, &r, &used) == 200 && !r.keep);
    snprintf(t, sizeof t, "GET /ipfs/%s?format=raw HTTP/2.0\r\n\r\n", cid);
    assert(req_status(t) == 505);
    snprintf(t, sizeof t, "GET /ipfs/%s?format=raw HTTP/1.1x\r\n\r\n", cid);
    assert(req_status(t) == 400);
    snprintf(t, sizeof t, "GET  /ipfs/%s?format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 400);
    snprintf(t, sizeof t, "GET\t/ipfs/%s?format=raw HTTP/1.1\r\nHost: h\r\n\r\n",
             cid);
    assert(req_status(t) == 400);
    assert(req_status("\r\n\r\n") == 400);
    assert(req_status("GET\r\n\r\n") == 400);

    // Fields.
    snprintf(t, sizeof t, "GET /ipfs/%s?format=raw HTTP/1.1\r\n\r\n", cid);
    assert(req_status(t) == 400); // no Host
    assert(req_status(get("Host: i\r\n")) == 400);
    assert(req_status(get("Content-Length: 0\r\n")) == 200);
    assert(req_status(get("Content-Length: 5\r\n")) == 400);
    assert(req_status(get("Content-Length: 00\r\n")) == 400);
    assert(req_status(get("Transfer-Encoding: chunked\r\n")) == 400);
    assert(req_status(get(" folded\r\n")) == 400);
    assert(req_status(get("X: a\r\n folded\r\n")) == 400);
    assert(req_status(get("X : a\r\n")) == 400);
    assert(req_status(get("no colon\r\n")) == 400);
    assert(req_status(get(":empty name\r\n")) == 400);
    assert(req_status(get("X: a\nY: b\r\n")) == 400);
    assert(req_status(get("X: a\rb\r\n")) == 400);
    assert(req_status(get("X: a\x7f\r\n")) == 400);
    assert(req_status(get("X: \t a \t\r\n")) == 200);
    assert(req_status(get("X: caf\xc3\xa9\r\n")) == 200); // obs-text
    {
        char nul[512];
        int n = snprintf(nul, sizeof nul,
                         "GET /ipfs/%s?format=raw HTTP/1.1\r\nHost: h\r\nX: "
                         "a_b\r\n\r\n",
                         cid);
        char *u = strchr(nul + 60, '_');
        *u = 0;
        cf_http_req rr;
        size_t uu;
        assert(cf_http_request(&rr, nul, (size_t)n, &uu) == 400);
    }
    assert(req(get("Connection: keep-alive, Close\r\n"), &r, &used) == 200 &&
           !r.keep);
    assert(req(get("Cache-Control: max-age=0, only-if-cached\r\n"), &r,
               &used) == 200 &&
           r.only_if_cached);
    char extra[512];
    snprintf(extra, sizeof extra, "If-None-Match: \"x\", \"%s.raw\"\r\n", cid);
    assert(req(get(extra), &r, &used) == 200 && r.not_modified);
    snprintf(extra, sizeof extra, "If-None-Match: W/\"%s.raw\"\r\n", cid);
    assert(req(get(extra), &r, &used) == 200 && r.not_modified);
    assert(req(get("If-None-Match: *\r\n"), &r, &used) == 200 &&
           r.not_modified);
    snprintf(extra, sizeof extra, "If-None-Match: \"%s\"\r\n", cid);
    assert(req(get(extra), &r, &used) == 200 && !r.not_modified);

    // A comma inside a quoted tag does not start a new element.
    assert(req(get("If-None-Match: \"a,*,b\"\r\n"), &r, &used) == 200 &&
           !r.not_modified);
    assert(req(get("If-None-Match: \"a\", *\r\n"), &r, &used) == 200 &&
           !r.not_modified); // * is only valid alone
    assert(req(get("If-None-Match: W/\"x\",W/\"y\"\r\n"), &r, &used) == 200 &&
           !r.not_modified);
    snprintf(extra, sizeof extra, "If-None-Match: \"a,b\",\"%s.raw\"\r\n", cid);
    assert(req(get(extra), &r, &used) == 200 && r.not_modified);

    // q=0 in Accept excludes the type.
    snprintf(t, sizeof t,
             "GET /ipfs/%s HTTP/1.1\r\nHost: h\r\nAccept: %s\r\n\r\n", cid,
             "application/vnd.ipld.raw;q=0");
    assert(req_status(t) == 406);
    snprintf(t, sizeof t,
             "GET /ipfs/%s HTTP/1.1\r\nHost: h\r\nAccept: %s\r\n\r\n", cid,
             "application/vnd.ipld.raw ; Q=0.000, text/html");
    assert(req_status(t) == 406);
    snprintf(t, sizeof t,
             "GET /ipfs/%s HTTP/1.1\r\nHost: h\r\nAccept: %s\r\n\r\n", cid,
             "application/vnd.ipld.raw;q=0.001");
    assert(req_status(t) == 200);
    snprintf(t, sizeof t,
             "GET /ipfs/%s HTTP/1.1\r\nHost: h\r\nAccept: %s\r\n\r\n", cid,
             "application/vnd.ipld.raw;q=0, application/vnd.ipld.raw");
    assert(req_status(t) == 200);

    // Host must be an authority.
    snprintf(t, sizeof t, "GET /ipfs/%s?format=raw HTTP/1.1\r\nHost: %s\r\n\r\n",
             cid, "bad host");
    assert(req_status(t) == 400);
    snprintf(t, sizeof t, "GET /ipfs/%s?format=raw HTTP/1.1\r\nHost: %s\r\n\r\n",
             cid, "a/b");
    assert(req_status(t) == 400);
    snprintf(t, sizeof t, "GET /ipfs/%s?format=raw HTTP/1.1\r\nHost: %s\r\n\r\n",
             cid, "[::1]:8080");
    assert(req_status(t) == 200);
    snprintf(t, sizeof t, "GET /ipfs/%s?format=raw HTTP/1.1\r\nHost:\r\n\r\n",
             cid);
    assert(req_status(t) == 200); // empty is allowed (RFC 9112 3.2)

    // Field count: Host and 31 more is the limit.
    char many[4096] = "";
    for (int i = 0; i < 31; i++)
        strcat(many, "X: y\r\n");
    assert(req_status(get(many)) == 200);
    strcat(many, "X: y\r\n");
    assert(req_status(get(many)) == 431);

    // Size: a head of exactly the limit is whole; past it, 431 or 414.
    const char *base = get("Pad: ");
    size_t pad = CF_HTTP_HEAD_MAX - strlen(base) - 2;
    char *big = malloc(CF_HTTP_HEAD_MAX + 64);
    size_t n = strlen(base);
    memcpy(big, base, n);
    n -= 2; // before the blank line
    memset(big + n, 'a', pad);
    n += pad;
    memcpy(big + n, "\r\n\r\n", 4);
    n += 4;
    assert(n == CF_HTTP_HEAD_MAX);
    assert(cf_http_request(&r, big, n, &used) == 200 && used == n);
    memmove(big + 101, big + 100, n - 100);
    big[100] = 'a';
    assert(cf_http_request(&r, big, n + 1, &used) == 431);
    // Too large, but still HEAD: the answer must have no body.
    memcpy(big, "HEAD ", 5);
    assert(cf_http_request(&r, big, n + 1, &used) == 431 && r.head);
    memset(big, 'a', CF_HTTP_HEAD_MAX);
    memcpy(big, "HEAD /", 6);
    assert(cf_http_request(&r, big, CF_HTTP_HEAD_MAX, &used) == 414 && r.head);
    memset(big, 'a', CF_HTTP_HEAD_MAX);
    assert(cf_http_request(&r, big, CF_HTTP_HEAD_MAX - 1, &used) == 0);
    assert(cf_http_request(&r, big, CF_HTTP_HEAD_MAX, &used) == 414);
    // Bare LF line ends never end a head.
    memcpy(big, "GET / HTTP/1.1\n\n", 16);
    assert(cf_http_request(&r, big, CF_HTTP_HEAD_MAX, &used) == 414);
    free(big);
}

static int resp(const char *text, cf_http_resp *r)
{
    size_t len = strlen(text), used;
    char *p = malloc(len ? len : 1);
    memcpy(p, text, len);
    int err = cf_http_response(r, p, len, &used);
    free(p);
    if (!err)
        assert(used == len || used == 0);
    return err ? -1 : used ? 1 : 0;
}

static void responses(void)
{
    cf_http_resp r;
    const char *ok = "HTTP/1.1 200 OK\r\n"
                     "Content-Type: application/vnd.ipld.raw\r\n"
                     "Content-Length: 1234\r\n"
                     "\r\n";
    assert(resp(ok, &r) == 1);
    assert(r.status == 200 && r.has_length && r.length == 1234 && r.raw &&
           r.keep && !r.coded);
    for (size_t n = 0; n < strlen(ok); n++) {
        size_t used;
        char *p = malloc(n ? n : 1);
        memcpy(p, ok, n);
        assert(!cf_http_response(&r, p, n, &used) && !used);
        free(p);
    }
    assert(resp("HTTP/1.1 404 Not Found\r\n\r\n", &r) == 1 && r.status == 404);
    assert(resp("HTTP/1.1 200\r\n\r\n", &r) == 1 && r.status == 200);
    assert(resp("HTTP/1.1 200 \r\n\r\n", &r) == 1);
    assert(resp("HTTP/1.0 200 OK\r\n\r\n", &r) == 1 && !r.keep);
    assert(resp("HTTP/1.1 20 OK\r\n\r\n", &r) == -1);
    assert(resp("HTTP/1.1 2000 OK\r\n\r\n", &r) == -1);
    assert(resp("HTTP/1.1 999 Error\r\n\r\n", &r) == -1);
    assert(resp("HTTP/1.1 600 X\r\n\r\n", &r) == -1);
    assert(resp("HTTP/1.1 099 X\r\n\r\n", &r) == -1);
    assert(resp("HTTP/1.1 100 X\r\n\r\n", &r) == 1);
    assert(resp("HTTP/1.1 599 X\r\n\r\n", &r) == 1);
    assert(resp("HTTP/2 200 OK\r\n\r\n", &r) == -1);
    assert(resp("http/1.1 200 OK\r\n\r\n", &r) == -1);
    assert(resp("HTTP/1.1 200 O\x01K\r\n\r\n", &r) == -1);
    assert(resp("\r\n\r\n", &r) == -1);
    assert(resp("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n", &r) == 1 &&
           r.has_length && !r.length);
    static const char *const bad_lengths[] = {
        "-1", "+5", "1 2", "5, 5", "", "0x10", "12345678901234567890", "1.0"};
    for (size_t i = 0; i < sizeof bad_lengths / sizeof *bad_lengths; i++) {
        char t[256];
        snprintf(t, sizeof t, "HTTP/1.1 200 OK\r\nContent-Length: %s\r\n\r\n",
                 bad_lengths[i]);
        assert(resp(t, &r) == -1);
    }
    assert(resp("HTTP/1.1 200 OK\r\nContent-Length: 9999999999999999999\r\n\r\n",
                &r) == 1 &&
           r.length == UINT64_C(9999999999999999999));
    assert(resp("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 5\r\n"
                "\r\n",
                &r) == 1);
    assert(resp("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 6\r\n"
                "\r\n",
                &r) == -1);
    assert(resp("HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.raw; "
                "x=y\r\n\r\n",
                &r) == 1 &&
           r.raw);
    assert(resp("HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n\r\n", &r) ==
               1 &&
           !r.raw);
    assert(resp("HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.rawx"
                "\r\n\r\n",
                &r) == 1 &&
           !r.raw);
    assert(resp("HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.raw\r\n"
                "Content-Type: text/html\r\n\r\n",
                &r) == 1 &&
           !r.raw);
    assert(resp("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n", &r) ==
               1 &&
           r.coded);
    assert(resp("HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n", &r) == 1 &&
           !r.keep);
    assert(resp("HTTP/1.1 200 OK\r\n folded\r\n\r\n", &r) == -1);
    assert(resp("HTTP/1.1 200 OK\r\nX: a\nb\r\n\r\n", &r) == -1);
    char many[4096] = "HTTP/1.1 200 OK\r\n";
    for (int i = 0; i < CF_HTTP_RESP_FIELDS; i++)
        strcat(many, "X: y\r\n");
    strcat(many, "\r\n");
    assert(resp(many, &r) == 1);
    many[strlen(many) - 2] = 0;
    strcat(many, "X: y\r\n\r\n");
    assert(resp(many, &r) == -1);
    char *big = malloc(CF_HTTP_HEAD_MAX);
    memset(big, 'a', CF_HTTP_HEAD_MAX);
    size_t used;
    assert(!cf_http_response(&r, big, CF_HTTP_HEAD_MAX - 1, &used) && !used);
    assert(cf_http_response(&r, big, CF_HTTP_HEAD_MAX, &used) == CF_E_HTTP);
    free(big);
}

static uint64_t rng = 0x9e3779b97f4a7c15u;

static uint64_t rnd(void) // xorshift64*
{
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return rng * 0x2545f4914f6cdd1du;
}

static size_t below(size_t n)
{
    return n ? (size_t)(rnd() % n) : 0;
}

enum { CAP = 1024 };

static size_t damage(char *p, size_t len)
{
    static const char edge[] = "\r\n :;,\"\t/?&=\0\x7f\x80\xff";
    switch (below(6)) {
    case 0:
        if (len)
            p[below(len)] ^= (char)(1u << below(8));
        return len;
    case 1:
        if (len)
            p[below(len)] = (char)rnd();
        return len;
    case 2:
        if (len)
            p[below(len)] = edge[below(sizeof edge - 1)];
        return len;
    case 3: // insert
        if (len < CAP) {
            size_t at = below(len + 1);
            memmove(p + at + 1, p + at, len - at);
            p[at] = edge[below(sizeof edge - 1)];
            return len + 1;
        }
        return len;
    case 4: // delete
        if (len) {
            size_t at = below(len);
            memmove(p + at, p + at + 1, len - at - 1);
            return len - 1;
        }
        return len;
    default:
        return below(len + 1); // truncate
    }
}

static void check_req(const char *p, size_t len)
{
    char *q = malloc(len ? len : 1);
    memcpy(q, p, len);
    cf_http_req r;
    size_t used;
    int s = cf_http_request(&r, q, len, &used);
    assert(s == 0 || s == 200 || s == 400 || s == 404 || s == 405 ||
           s == 406 || s == 414 || s == 431 || s == 505);
    assert(s == 200 ? used >= 4 && used <= len &&
                          !memcmp(q + used - 4, "\r\n\r\n", 4)
                    : used == 0);
    free(q);
}

static void check_resp(const char *p, size_t len)
{
    char *q = malloc(len ? len : 1);
    memcpy(q, p, len);
    cf_http_resp r;
    size_t used;
    int err = cf_http_response(&r, q, len, &used);
    assert(err == CF_OK || err == CF_E_HTTP);
    if (err)
        assert(r.why && !used);
    else if (used)
        assert(used >= 4 && used <= len && !memcmp(q + used - 4, "\r\n\r\n", 4) &&
               r.status <= 999);
    free(q);
}

static void fuzz(unsigned long iterations)
{
    static const char *const reqs[] = {
        ("GET /ipfs/bafkreigpvygueshxcqxxwf7ye3gxuumsqdrrev3wsduvpaynepopgwr774"
         "?format=raw HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nAccept: "
         "application/vnd.ipld.raw\r\nIf-None-Match: W/\"a\", *\r\n"
         "Connection: keep-alive\r\nCache-Control: only-if-cached\r\n\r\n"),
        ("HEAD /ipfs/QmVkrjoC6GKcyTTjtnVsCshp8VF9KHHzW71RtwVD2E3sxt HTTP/1.0\r\n"
         "Accept: text/html, application/vnd.ipld.raw;q=1\r\n\r\n"),
        "GET /ipfs/bafkqaaa?format=raw&x=1 HTTP/1.1\r\nHost: h\r\n\r\n"};
    static const char *const resps[] = {
        ("HTTP/1.1 200 OK\r\nContent-Type: application/vnd.ipld.raw\r\n"
         "Content-Length: 262144\r\nConnection: close\r\nX-A: b\r\n\r\nbody"),
        ("HTTP/1.0 404 Not Found\r\nContent-Length: 10\r\n"
         "Transfer-Encoding: chunked\r\n\r\n")};
    char p[CAP];
    for (unsigned long i = 0; i < iterations; i++) {
        bool request = rnd() & 1;
        const char *seed = request ? reqs[below(3)] : resps[below(2)];
        size_t len = strlen(seed);
        memcpy(p, seed, len);
        unsigned edits = 1 + (unsigned)below(4);
        for (unsigned e = 0; e < edits; e++)
            len = damage(p, len);
        if (!below(16)) { // random bytes
            len = below(CAP);
            for (size_t k = 0; k < len; k++)
                p[k] = (char)rnd();
        }
        if (request)
            check_req(p, len);
        else
            check_resp(p, len);
    }
}

int main(int argc, char **argv)
{
    unsigned long iterations = argc > 1 ? strtoul(argv[1], NULL, 10) : 200000;
    if (argc > 2)
        rng = strtoull(argv[2], NULL, 10) | 1;
    requests();
    responses();
    fuzz(iterations);
    printf("test_http: ok (%lu fuzz inputs)\n", iterations);
    return 0;
}
