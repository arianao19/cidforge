#ifndef CF_NET_H
#define CF_NET_H

// Blocks over plain TCP, as raw block responses of the IPFS HTTP trustless
// gateway: a server (cf_serve) and a client (cf_fetch_block). No TLS. Every
// socket is nonblocking and every wait has a deadline. See DESIGN.md.

#include "store.h"

enum {
    CF_ADDR_MAX = 300,         // HOST:PORT as text
    CF_CONN_MAX = 64,          // connections a server holds at once
    CF_SERVE_TIMEOUT_MS = 10000, // per request, and per stalled write
    CF_DRAIN_MS = 2000,          // reading after a closing response
    CF_ACCEPT_PAUSE_MS = 100     // listener rest when out of descriptors
};

// Monotonic milliseconds.
uint64_t cf_now_ms(void);
// Once, before any socket: a peer that hangs up must fail a send, not
// kill the process with SIGPIPE.
void cf_net_init(void);
// Closes a socket; -1 is ignored.
void cf_net_close(int fd);

// HOST:PORT or [V6]:PORT, shorter than CF_ADDR_MAX.
bool cf_net_addr_valid(const char *addr);
// A listening socket on HOST:PORT ("[::1]:PORT" for IPv6; port 0 picks
// one, returned in *port). The first address of a name that works; an IPv6
// one takes no IPv4. -1 with *why on failure.
int cf_net_listen(const char *addr, unsigned *port, const char **why);

// Serves raw blocks from s until poll fails; then closes its connections
// (not the listener) and returns CF_E_IO with errno set. Single
// threaded: one poll over the listener and up to CF_CONN_MAX connections.
int cf_serve(cf_store *s, int listener);

typedef struct {
    const char *addr; // HOST:PORT
    int fd;           // -1 when not connected
    unsigned faults;  // network failures in a row
    bool down;        // not asked again in this run
} cf_peer;

// Called for each failure of one peer for one block.
typedef void (*cf_peer_fn)(void *ctx, const cf_peer *peer, const cf_cid *cid,
                           const char *why);

typedef struct {
    cf_store *store;
    cf_peer *peers;
    size_t npeers;
    int timeout_ms;   // connect, and each whole response
    cf_peer_fn report;
    void *report_ctx;
    uint8_t *buf;     // CF_BLOCK_MAX bytes, the caller's
    uint64_t fetched; // blocks stored
    uint64_t bytes;   // their bytes
} cf_fetch;

// Asks the peers in order for cid; the first answer that hashes to cid is
// stored. Fits cf_walk's fetch hook. Fails with the worst failure seen:
// CF_E_CORRUPT over CF_E_NOTFOUND over the rest.
int cf_fetch_block(void *ctx, const cf_cid *cid);

#endif
