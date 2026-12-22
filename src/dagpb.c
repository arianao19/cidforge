#include "dagpb.h"

#include <string.h>

enum { VARINT = 0, BYTES = 2 }; // the protobuf wire types used here

typedef struct {
    uint8_t *p;
    size_t len, cap;
    bool full;
} Out;

static void put(Out *o, const void *bytes, size_t n)
{
    if (o->full || o->cap - o->len < n) {
        o->full = true;
        return;
    }
    if (n)
        memcpy(o->p + o->len, bytes, n);
    o->len += n;
}

static void put_varint(Out *o, uint64_t v)
{
    uint8_t b[CF_VARINT_MAX];
    put(o, b, cf_varint_put(b, v));
}

static void put_bytes(Out *o, unsigned field, const void *bytes, size_t n)
{
    put_varint(o, field << 3 | BYTES);
    put_varint(o, n);
    put(o, bytes, n);
}

static size_t varint_len(uint64_t v)
{
    uint8_t b[CF_VARINT_MAX];
    return cf_varint_put(b, v);
}

typedef struct {
    const uint8_t *p;
    size_t len, at;
} In;

static bool get_varint(In *in, size_t max, uint64_t *v)
{
    size_t n = cf_varint_get(in->p + in->at, in->len - in->at, max, v);
    in->at += n;
    return n != 0;
}

// Keys are uint32 varints; field 0 does not exist.
static bool get_key(In *in, unsigned *field, unsigned *type)
{
    uint64_t key;
    if (!get_varint(in, 5, &key) || key >> 32 || key >> 3 == 0)
        return false;
    *field = (unsigned)(key >> 3);
    *type = (unsigned)(key & 7);
    return true;
}

static bool get_bytes(In *in, const uint8_t **bytes, size_t *n)
{
    uint64_t len;
    if (!get_varint(in, CF_VARINT_MAX, &len) || len > in->len - in->at)
        return false;
    *bytes = in->p + in->at;
    *n = (size_t)len;
    in->at += (size_t)len;
    return true;
}

// Hash (required), Name, Tsize: in this order, each at most once.
static int link_decode(cf_pblink *l, const uint8_t *p, size_t len)
{
    memset(l, 0, sizeof *l);
    In in = {p, len, 0};
    unsigned last = 0, field, type;
    bool has_hash = false;
    while (in.at < in.len) {
        if (!get_key(&in, &field, &type) || field <= last)
            return CF_E_PB;
        last = field;
        const uint8_t *b;
        size_t n;
        if (field == 1 && type == BYTES) {
            if (!get_bytes(&in, &b, &n))
                return CF_E_PB;
            int err = cf_cid_get(&l->cid, b, n);
            if (err == CF_E_VARINT || err == CF_E_CID)
                return CF_E_PB;
            if (err)
                return err; // valid elsewhere, not here: say which part
            has_hash = true;
        } else if (field == 2 && type == BYTES) {
            if (!get_bytes(&in, &l->name, &l->name_len))
                return CF_E_PB;
            l->has_name = true;
        } else if (field == 3 && type == VARINT) {
            if (!get_varint(&in, CF_VARINT_MAX, &l->tsize))
                return CF_E_PB;
            l->has_tsize = true;
        } else {
            return CF_E_PB;
        }
    }
    return has_hash ? CF_OK : CF_E_PB;
}

// dag-pb orders links by Name bytes, a prefix first; no Name is the empty
// one. Equal names keep their order.
static bool name_before(const cf_pblink *a, const cf_pblink *b)
{
    size_t n = a->name_len < b->name_len ? a->name_len : b->name_len;
    int c = n ? memcmp(a->name, b->name, n) : 0;
    return c ? c < 0 : a->name_len < b->name_len;
}

int cf_pb_decode(cf_pbnode *n, const uint8_t *p, size_t len)
{
    cf_pblink prev;
    memset(&prev, 0, sizeof prev);
    memset(n, 0, sizeof *n);
    n->links = p;
    In in = {p, len, 0};
    while (in.at < in.len) {
        unsigned field, type;
        const uint8_t *b;
        size_t blen;
        if (!get_key(&in, &field, &type) || type != BYTES ||
            !get_bytes(&in, &b, &blen))
            return CF_E_PB;
        if (n->has_data)
            return CF_E_PB; // nothing may follow Data
        if (field == 2) {
            cf_pblink link;
            int err = link_decode(&link, b, blen);
            if (err)
                return err;
            if (n->nlinks && name_before(&link, &prev))
                return CF_E_PB;
            prev = link;
            n->nlinks++;
            n->links_len = in.at;
        } else if (field == 1) {
            n->has_data = true;
            n->data = b;
            n->data_len = blen;
        } else {
            return CF_E_PB;
        }
    }
    return CF_OK;
}

bool cf_pb_link(const cf_pbnode *n, size_t *at, cf_pblink *link)
{
    if (*at >= n->links_len)
        return false;
    In in = {n->links, n->links_len, *at};
    unsigned field, type;
    const uint8_t *b;
    size_t blen;
    // Checked by cf_pb_decode; checked again so a misuse cannot overrun.
    if (!get_key(&in, &field, &type) || !get_bytes(&in, &b, &blen) ||
        link_decode(link, b, blen) != CF_OK)
        return false;
    *at = in.at;
    return true;
}

static size_t link_len(const cf_pblink *l, size_t cid_len)
{
    size_t n = 1 + varint_len(cid_len) + cid_len;
    if (l->has_name)
        n += 1 + varint_len(l->name_len) + l->name_len;
    if (l->has_tsize)
        n += 1 + varint_len(l->tsize);
    return n;
}

size_t cf_pb_encode(uint8_t *out, size_t cap, const cf_pblink *links,
                    size_t nlinks, const uint8_t *data, size_t data_len,
                    bool has_data)
{
    Out o = {out, 0, cap, false};
    for (size_t i = 0; i < nlinks; i++) {
        const cf_pblink *l = &links[i];
        if (i && name_before(l, &links[i - 1]))
            return 0;
        uint8_t cid[CF_CID_BIN_MAX];
        size_t cid_len = cf_cid_put(&l->cid, cid);
        if (!cid_len)
            return 0;
        put_varint(&o, 2 << 3 | BYTES);
        put_varint(&o, link_len(l, cid_len));
        put_bytes(&o, 1, cid, cid_len);
        if (l->has_name)
            put_bytes(&o, 2, l->name, l->name_len);
        if (l->has_tsize) {
            put_varint(&o, 3 << 3 | VARINT);
            put_varint(&o, l->tsize);
        }
    }
    if (has_data)
        put_bytes(&o, 1, data, data_len);
    return o.full ? 0 : o.len;
}

// UnixTime: Seconds (1, int64, required) then FractionalNanoseconds (2,
// fixed32, 1 to 999999999), each once.
static bool unix_time(const uint8_t *p, size_t len)
{
    In in = {p, len, 0};
    unsigned field, type;
    uint64_t seconds;
    if (!get_key(&in, &field, &type) || field != 1 || type != VARINT ||
        !get_varint(&in, CF_VARINT_MAX, &seconds))
        return false;
    if (in.at == in.len)
        return true;
    if (!get_key(&in, &field, &type) || field != 2 || type != 5 ||
        in.len - in.at != 4)
        return false;
    const uint8_t *b = p + in.at;
    uint32_t nanos = (uint32_t)b[0] | (uint32_t)b[1] << 8 |
                     (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    return nanos >= 1 && nanos <= 999999999;
}

int cf_unixfs_decode(cf_unixfs *u, const uint8_t *p, size_t len)
{
    memset(u, 0, sizeof *u);
    In in = {p, len, 0};
    unsigned last = 0, field, type;
    bool has_type = false;
    while (in.at < in.len) {
        size_t start = in.at;
        uint64_t v = 0;
        const uint8_t *b;
        size_t n;
        if (!get_key(&in, &field, &type) || field < last ||
            (field == last && field != 4))
            return CF_E_UNIXFS;
        last = field;
        bool ok;
        switch (field) {
        case 1: // Type
            ok = type == VARINT && get_varint(&in, CF_VARINT_MAX, &v) &&
                 v <= CF_UFS_HAMT;
            u->type = (unsigned)v;
            has_type = true;
            break;
        case 2: // Data
            ok = type == BYTES && get_bytes(&in, &u->data, &u->data_len);
            break;
        case 3: // filesize
            ok = type == VARINT &&
                 get_varint(&in, CF_VARINT_MAX, &u->filesize);
            u->has_filesize = true;
            break;
        case 4: // blocksizes: contiguous, since fields ascend
            ok = type == VARINT && get_varint(&in, CF_VARINT_MAX, &v);
            if (!u->nsizes++)
                u->sizes = p + start;
            u->sizes_len = in.at - (size_t)(u->sizes - p);
            break;
        case 5: // hashType
        case 6: // fanout
            ok = type == VARINT && get_varint(&in, CF_VARINT_MAX, &v);
            break;
        case 7: // mode, a uint32
            ok = type == VARINT && get_varint(&in, CF_VARINT_MAX, &v) &&
                 v <= UINT32_MAX;
            break;
        case 8: // mtime, a UnixTime message
            ok = type == BYTES && get_bytes(&in, &b, &n) && unix_time(b, n);
            break;
        default:
            ok = false;
        }
        if (!ok)
            return CF_E_UNIXFS;
    }
    return has_type ? CF_OK : CF_E_UNIXFS;
}

bool cf_unixfs_size(const cf_unixfs *u, size_t *at, uint64_t *size)
{
    if (*at >= u->sizes_len)
        return false;
    In in = {u->sizes, u->sizes_len, *at};
    unsigned field, type;
    if (!get_key(&in, &field, &type) || field != 4 || type != VARINT ||
        !get_varint(&in, CF_VARINT_MAX, size))
        return false;
    *at = in.at;
    return true;
}

size_t cf_unixfs_file(uint8_t *out, size_t cap, uint64_t filesize,
                      const uint64_t *sizes, size_t nsizes)
{
    Out o = {out, 0, cap, false};
    put_varint(&o, 1 << 3 | VARINT);
    put_varint(&o, CF_UFS_FILE);
    put_varint(&o, 3 << 3 | VARINT);
    put_varint(&o, filesize);
    for (size_t i = 0; i < nsizes; i++) {
        put_varint(&o, 4 << 3 | VARINT);
        put_varint(&o, sizes[i]);
    }
    return o.full ? 0 : o.len;
}
