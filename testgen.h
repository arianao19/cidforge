#ifndef CF_TESTGEN_H
#define CF_TESTGEN_H

// The test inputs: a byte stream from xorshift64* and a seed, the same on
// every host (bytes are taken from each word low byte first, by shifts).

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t state;
    uint64_t word;
    unsigned left; // bytes of word not yet used
} testgen;

static void testgen_init(testgen *g, uint64_t seed)
{
    g->state = seed * 0x9e3779b97f4a7c15u + 1; // never 0
    g->left = 0;
}

static void testgen_fill(testgen *g, uint8_t *p, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (!g->left) {
            g->state ^= g->state >> 12;
            g->state ^= g->state << 25;
            g->state ^= g->state >> 27;
            g->word = g->state * 0x2545f4914f6cdd1du;
            g->left = 8;
        }
        p[i] = (uint8_t)g->word;
        g->word >>= 8;
        g->left--;
    }
}

#endif
