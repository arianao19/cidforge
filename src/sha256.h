#ifndef CF_SHA256_H
#define CF_SHA256_H

#include <stddef.h>
#include <stdint.h>

// FIPS 180-4 SHA-256 of len bytes. Big-endian loads and stores byte by
// byte: no alignment or host byte order assumed.
void cf_sha256(const void *data, size_t len, uint8_t out[32]);

#endif
