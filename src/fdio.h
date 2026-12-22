#ifndef CF_FDIO_H
#define CF_FDIO_H

// Whole reads and writes on a descriptor, over short counts and EINTR.
// Not io.h: with -Isrc that would hide the Windows header of that name.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

// Reads up to len bytes; fewer only at the end of the input. -1 on error,
// with errno set.
ssize_t cf_read_full(int fd, uint8_t *p, size_t len);
// False on error, with errno set.
bool cf_write_full(int fd, const uint8_t *p, size_t len);

#endif
