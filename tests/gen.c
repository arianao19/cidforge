#include "testgen.h"

#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

// gen SEED SIZE: the test input of SIZE bytes for SEED, to stdout. The
// script that made the Kubo vectors feeds these same bytes to ipfs add.
int main(int argc, char **argv)
{
    if (argc != 3) {
        fputs("usage: gen SEED SIZE\n", stderr);
        return 2;
    }
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    testgen g;
    testgen_init(&g, strtoull(argv[1], NULL, 10));
    unsigned long long size = strtoull(argv[2], NULL, 10);
    static uint8_t buf[65536];
    while (size) {
        size_t n = size < sizeof buf ? (size_t)size : sizeof buf;
        testgen_fill(&g, buf, n);
        if (fwrite(buf, 1, n, stdout) != n)
            return 1;
        size -= n;
    }
    return fflush(stdout) ? 1 : 0;
}
