#include "http.h"

#include <string.h>

typedef struct {
    const char *p;
    size_t len;
} span;

static bool tchar(unsigned char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') || (c && strchr("!#$%&'*+-.^_`|~", c));
}

static unsigned char lower(unsigned char c)
{
    return c >= 'A' && c <= 'Z' ? (unsigned char)(c + 32) : c;
}

// s is the lowercase literal; case is ignored in the span only.
static bool ieq(span a, const char *s)
{
    if (strlen(s) != a.len)
        return false;
    for (size_t i = 0; i < a.len; i++)
        if (lower((unsigned char)a.p[i]) != (unsigned char)s[i])
            return false;
    return true;
}

static bool eq(span a, const char *s)
{
    return strlen(s) == a.len && !memcmp(a.p, s, a.len);
}

static span trim(const char *p, size_t len) // optional whitespace
{
    while (len && (*p == ' ' || *p == '\t')) {
        p++;
        len--;
    }
    while (len && (p[len - 1] == ' ' || p[len - 1] == '\t'))
        len--;
    return (span){p, len};
}

// The element after *at in a comma-separated list, trimmed and without its
// parameters (after ';'). Empty elements are skipped (RFC 9110 5.6.1).
static bool next_elem(span list, size_t *at, span *out)
{
    while (*at < list.len) {
        size_t start = *at, end;
        while (*at < list.len && list.p[*at] != ',')
            (*at)++;
        end = *at;
        if (*at < list.len)
            (*at)++;
        const char *semi = memchr(list.p + start, ';', end - start);
        if (semi)
            end = (size_t)(semi - list.p);
        *out = trim(list.p + start, end - start);
        if (out->len)
            return true;
    }
    return false;
}

static bool has_elem(span list, const char *lit)
{
    size_t at = 0;
    span e;
    while (next_elem(list, &at, &e))
        if (ieq(e, lit))
            return true;
    return false;
}

// Length of the head through its CRLF CRLF, or 0 if not within the limit.
static size_t head_len(const char *p, size_t len)
{
    if (len > CF_HTTP_HEAD_MAX)
        len = CF_HTTP_HEAD_MAX;
    for (size_t i = 3; i < len; i++)
        if (p[i] == '\n' && p[i - 1] == '\r' && p[i - 2] == '\n' &&
            p[i - 3] == '\r')
            return i + 1;
    return 0;
}

// The line at *at, without its CRLF; false at the empty line that ends the
// head. head_len found that line, so the scan stops there at the latest.
// A lone CR or LF stays in the line, for the caller to refuse.
static bool next_line(const char *p, size_t len, size_t *at, span *line)
{
    size_t start = *at, i = start;
    while (i + 1 < len && !(p[i] == '\r' && p[i + 1] == '\n'))
        i++;
    *line = (span){p + start, i - start};
    *at = i + 2;
    return i > start;
}

// name ":" OWS value OWS. No whitespace before the colon or at the start of
// the line (obsolete folding); no control bytes but HT in the value.
static bool field(span line, span *name, span *value)
{
    size_t i = 0;
    while (i < line.len && tchar((unsigned char)line.p[i]))
        i++;
    if (!i || i == line.len || line.p[i] != ':')
        return false;
    *name = (span){line.p, i};
    for (size_t j = i + 1; j < line.len; j++) {
        unsigned char c = (unsigned char)line.p[j];
        if (c != '\t' && (c < 0x20 || c == 0x7f))
            return false;
    }
    *value = trim(line.p + i + 1, line.len - i - 1);
    return true;
}

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

// Accept names the raw type with a quality above 0 (RFC 9110 12.4.2):
// "q=0" in any of its spellings excludes it.
static bool accepts_raw(span list)
{
    size_t at = 0;
    while (at < list.len) {
        size_t start = at;
        while (at < list.len && list.p[at] != ',')
            at++;
        span elem = {list.p + start, at - start};
        if (at < list.len)
            at++;
        const char *end = elem.p + elem.len;
        const char *semi = memchr(elem.p, ';', elem.len);
        span type = trim(elem.p, (size_t)((semi ? semi : end) - elem.p));
        if (!ieq(type, "application/vnd.ipld.raw"))
            continue;
        bool zero = false;
        while (semi) {
            const char *from = semi + 1;
            semi = memchr(from, ';', (size_t)(end - from));
            span param = trim(from, (size_t)((semi ? semi : end) - from));
            if (param.len < 2 || lower((unsigned char)param.p[0]) != 'q' ||
                param.p[1] != '=')
                continue;
            // qvalue = "0" ["." 0*3DIGIT] / "1" ...: zero is 0, 0., 0.0...
            zero = param.len > 2 && param.p[2] == '0' &&
                   (param.len == 3 || param.p[3] == '.');
            for (size_t i = 4; zero && i < param.len; i++)
                zero = param.p[i] == '0';
        }
        if (!zero)
            return true;
    }
    return false;
}

// If-None-Match = "*" / #entity-tag, entity-tag = [W/] DQUOTE *etagc
// DQUOTE. Tags are taken whole, so a comma inside one splits nothing; a
// malformed list matches nothing.
static bool tag_matches(span v, const char *etag)
{
    if (eq(v, "*"))
        return true;
    size_t i = 0;
    for (;;) {
        while (i < v.len && (v.p[i] == ' ' || v.p[i] == '\t' || v.p[i] == ','))
            i++;
        if (i == v.len)
            return false;
        if (v.len - i >= 2 && !memcmp(v.p + i, "W/", 2))
            i += 2;
        if (i == v.len || v.p[i] != '"')
            return false;
        const char *close = memchr(v.p + i + 1, '"', v.len - i - 1);
        if (!close)
            return false;
        span tag = {v.p + i, (size_t)(close - (v.p + i)) + 1};
        if (eq(tag, etag))
            return true;
        i = (size_t)(close - v.p) + 1;
    }
}

// uri-host [":" port] (RFC 3986), or empty: the characters an authority
// may hold. Enough to refuse spaces, slashes and other junk.
static bool authority(span v)
{
    for (size_t i = 0; i < v.len; i++) {
        unsigned char c = (unsigned char)v.p[i];
        if (!(digit((char)c) || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') ||
              (c && strchr("-._~%!$&'()*+,;=:[]", c))))
            return false;
    }
    return true;
}

// /ipfs/{cid}[?{params}], nothing after the CID: the only form raw block
// requests have. *format: 0 absent, 1 raw, -1 anything else.
static int target(cf_http_req *r, span t, int *format)
{
    static const char prefix[] = "/ipfs/";
    *format = 0;
    if (t.len < sizeof prefix - 1 || memcmp(t.p, prefix, sizeof prefix - 1))
        return 404;
    span id = {t.p + sizeof prefix - 1, t.len - (sizeof prefix - 1)};
    span query = {NULL, 0};
    const char *q = memchr(id.p, '?', id.len);
    if (q) {
        query = (span){q + 1, (size_t)(id.p + id.len - q - 1)};
        id.len = (size_t)(q - id.p);
    }
    char text[CF_CID_STR_MAX];
    if (!id.len || id.len >= sizeof text || memchr(id.p, '/', id.len))
        return 400;
    memcpy(text, id.p, id.len);
    text[id.len] = 0;
    if (!strcmp(text, "bafkqaaa"))
        r->probe = true;
    else if (cf_cid_parse(&r->cid, text))
        return 400;
    size_t at = 0;
    while (at < query.len) {
        size_t start = at;
        while (at < query.len && query.p[at] != '&')
            at++;
        span param = {query.p + start, at - start};
        if (at < query.len)
            at++;
        if (param.len >= 7 && !memcmp(param.p, "format=", 7))
            *format = eq((span){param.p + 7, param.len - 7}, "raw") ? 1 : -1;
    }
    return 200;
}

// No whole head yet: 0 while more may come, else the status to refuse it.
static int unfinished(const char *p, size_t len)
{
    if (len < CF_HTTP_HEAD_MAX)
        return 0;
    for (size_t i = 1; i < CF_HTTP_HEAD_MAX; i++)
        if (p[i] == '\n' && p[i - 1] == '\r')
            return 431;
    return 414;
}

// method SP request-target SP HTTP-version, single spaces. 200, or the
// status to refuse it.
static int request_line(span line, span *method, span *t, bool *v11)
{
    const char *sp1 = memchr(line.p, ' ', line.len);
    if (!sp1)
        return 400;
    *method = (span){line.p, (size_t)(sp1 - line.p)};
    span rest = {sp1 + 1, line.len - method->len - 1};
    const char *sp2 = memchr(rest.p, ' ', rest.len);
    if (!sp2 || !method->len)
        return 400;
    *t = (span){rest.p, (size_t)(sp2 - rest.p)};
    span version = {sp2 + 1, rest.len - t->len - 1};
    for (size_t i = 0; i < method->len; i++)
        if (!tchar((unsigned char)method->p[i]))
            return 400;
    if (!t->len)
        return 400;
    for (size_t i = 0; i < t->len; i++)
        if (t->p[i] < 0x21 || t->p[i] > 0x7e)
            return 400;
    *v11 = eq(version, "HTTP/1.1");
    if (*v11 || eq(version, "HTTP/1.0"))
        return 200;
    bool other = version.len == 8 && !memcmp(version.p, "HTTP/", 5) &&
                 digit(version.p[5]) && version.p[6] == '.' &&
                 digit(version.p[7]);
    return other ? 505 : 400;
}

typedef struct {
    unsigned hosts, ntags;
    bool accept; // names the raw type
    bool close;
    span tags[CF_HTTP_REQ_FIELDS]; // If-None-Match values
} req_fields;

// The header fields from *at on. 200, or the status to refuse them.
static int request_fields(cf_http_req *r, const char *p, size_t len,
                          size_t *at, req_fields *f)
{
    span line, name, value;
    unsigned fields = 0;
    memset(f, 0, sizeof *f);
    while (next_line(p, len, at, &line)) {
        if (++fields > CF_HTTP_REQ_FIELDS)
            return 431;
        if (!field(line, &name, &value))
            return 400;
        if (ieq(name, "host")) {
            if (!authority(value))
                return 400;
            f->hosts++;
        } else if (ieq(name, "content-length") && !eq(value, "0")) {
            return 400; // requests have no body
        } else if (ieq(name, "transfer-encoding")) {
            return 400;
        } else if (ieq(name, "accept")) {
            f->accept |= accepts_raw(value);
        } else if (ieq(name, "connection")) {
            f->close |= has_elem(value, "close");
        } else if (ieq(name, "cache-control")) {
            r->only_if_cached |= has_elem(value, "only-if-cached");
        } else if (ieq(name, "if-none-match")) {
            f->tags[f->ntags++] = value;
        }
    }
    return 200;
}

static bool not_modified(const cf_http_req *r, const req_fields *f)
{
    char etag[CF_CID_STR_MAX + 8] = "\"bafkqaaa.raw\"";
    if (!r->probe) {
        char text[CF_CID_STR_MAX];
        cf_cid_format(&r->cid, text);
        strcpy(etag, "\"");
        strcat(etag, text);
        strcat(etag, ".raw\"");
    }
    for (unsigned i = 0; i < f->ntags; i++)
        if (tag_matches(f->tags[i], etag))
            return true;
    return false;
}

int cf_http_request(cf_http_req *r, const char *p, size_t len, size_t *used)
{
    memset(r, 0, sizeof *r);
    *used = 0;
    // Known before any limit is checked: a HEAD gets no body, errors too.
    r->head = len >= 5 && !memcmp(p, "HEAD ", 5);
    size_t hl = head_len(p, len);
    if (!hl)
        return unfinished(p, len);
    size_t at = 0;
    span line, method, t;
    bool v11;
    int err;
    if (!next_line(p, hl, &at, &line))
        return 400;
    if ((err = request_line(line, &method, &t, &v11)) != 200)
        return err;
    // A bad target is reported only if the rest of the head is good.
    int format;
    int status = target(r, t, &format);
    req_fields f;
    if ((err = request_fields(r, p, hl, &at, &f)) != 200)
        return err;
    // RFC 9112 3.2: exactly one Host in HTTP/1.1, at most one before.
    if (f.hosts > 1 || (v11 && !f.hosts))
        return 400;
    if (!r->head && !eq(method, "GET"))
        return 405;
    if (status != 200)
        return status;
    if (format < 0)
        return 400;
    if (!format && !f.accept)
        return 406;
    r->keep = v11 && !f.close;
    r->not_modified = not_modified(r, &f);
    *used = hl;
    return 200;
}

static int bad(cf_http_resp *r, const char *why)
{
    r->why = why;
    return CF_E_HTTP;
}

// HTTP-version SP 3DIGIT SP [reason]; the space is optional when the
// reason is empty, as some servers send it.
static bool status_line(cf_http_resp *r, span line)
{
    if (line.len < 12 ||
        (memcmp(line.p, "HTTP/1.1 ", 9) && memcmp(line.p, "HTTP/1.0 ", 9)) ||
        line.p[9] < '1' || line.p[9] > '5' || // 100 to 599 (RFC 9110 15)
        !digit(line.p[10]) || !digit(line.p[11]) ||
        (line.len > 12 && line.p[12] != ' '))
        return false;
    for (size_t i = 12; i < line.len; i++) {
        unsigned char c = (unsigned char)line.p[i];
        if (c != '\t' && (c < 0x20 || c == 0x7f))
            return false;
    }
    for (size_t i = 9; i < 12; i++)
        r->status = r->status * 10 + (unsigned)(line.p[i] - '0');
    r->keep = line.p[7] == '1';
    return true;
}

// 1 to 19 digits: no sign, no list, no overflow of 64 bits.
static bool content_length(span value, uint64_t *n)
{
    if (!value.len || value.len > 19)
        return false;
    *n = 0;
    for (size_t i = 0; i < value.len; i++) {
        if (!digit(value.p[i]))
            return false;
        *n = *n * 10 + (uint64_t)(value.p[i] - '0');
    }
    return true;
}

int cf_http_response(cf_http_resp *r, const char *p, size_t len, size_t *used)
{
    memset(r, 0, sizeof *r);
    *used = 0;
    size_t hl = head_len(p, len);
    if (!hl)
        return len < CF_HTTP_HEAD_MAX ? CF_OK
                                      : bad(r, "response head over 8192 bytes");
    size_t at = 0;
    span line, name, value;
    if (!next_line(p, hl, &at, &line) || !status_line(r, line))
        return bad(r, "malformed status line");
    unsigned fields = 0, types = 0;
    while (next_line(p, hl, &at, &line)) {
        if (++fields > CF_HTTP_RESP_FIELDS)
            return bad(r, "too many header fields");
        if (!field(line, &name, &value))
            return bad(r, "malformed header field");
        if (ieq(name, "content-length")) {
            uint64_t n;
            if (!content_length(value, &n))
                return bad(r, "bad Content-Length");
            if (r->has_length && n != r->length)
                return bad(r, "conflicting Content-Length");
            r->has_length = true;
            r->length = n;
        } else if (ieq(name, "transfer-encoding")) {
            r->coded = true;
        } else if (ieq(name, "content-type")) {
            const char *semi = memchr(value.p, ';', value.len);
            span type = trim(value.p, semi ? (size_t)(semi - value.p)
                                           : value.len);
            r->raw = ++types == 1 && ieq(type, "application/vnd.ipld.raw");
        } else if (ieq(name, "connection") && has_elem(value, "close")) {
            r->keep = false;
        }
    }
    *used = hl;
    return CF_OK;
}
