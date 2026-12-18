// SPDX-License-Identifier: MIT
// Run the same receiver as the board, bound only to IPv4 loopback.
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>

#include "benchmark.h"

int main(int argc, char **argv)
{
    if (argc != 2) {
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    benchmark_run(htonl(INADDR_LOOPBACK), htonl(UINT32_MAX), atoi(argv[1]), 3);
    return 0;
}
