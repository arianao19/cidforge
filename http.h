#ifndef CF_HTTP_H
#define CF_HTTP_H

// The HTTP/1.1 subset of the trustless gateway that raw blocks need: the
// head of a request (for serve) and of a response (for fetch), parsed from
// hostile bytes. Lines end in CRLF; obsolete line folding, bare LF and
// control bytes are refused. Requests carry no body; responses are framed by
// Content-Length only. See DESIGN.md.

#include "cid.h"

enum {
    CF_HTTP_HEAD_MAX = 8192, // start line and fields, the blank line included
    CF_HTTP_REQ_FIELDS = 32,
    CF_HTTP_RESP_FIELDS = 64 // gateways send many headers
};

typedef struct {
    bool head;           // HEAD, else GET
    bool probe;          // /ipfs/bafkqaaa, the identity CID probe
    cf_cid cid;          // unless probe
    bool keep;           // the connection may serve another request
    bool not_modified;   // If-None-Match names this block's Etag
    bool only_if_cached; // Cache-Control: only-if-cached
} cf_http_req;

// One request head from p[0..len). Returns 0 while it is incomplete and
// within limits, else the status to answer: 200 for a raw block request
// (fields set, *used its length), or 400, 404, 405, 406, 414, 431 or 505.
// r->head is set whenever the method was read.
int cf_http_request(cf_http_req *r, const char *p, size_t len, size_t *used);

typedef struct {
    unsigned status;
    bool has_length;
    uint64_t length;  // Content-Length
    bool coded;       // Transfer-Encoding present: refused by the caller
    bool raw;         // Content-Type is application/vnd.ipld.raw
    bool keep;        // the connection may serve another request
    const char *why;  // on CF_E_HTTP
} cf_http_resp;

// One response head from p[0..len). CF_OK with *used 0 while incomplete,
// CF_OK with *used its length when complete, CF_E_HTTP if malformed or over
// a limit (r->why says which).
int cf_http_response(cf_http_resp *r, const char *p, size_t len, size_t *used);

#endif
