#include "msvc_compat.h"
/*
 * main.c — Dev-build entry point for Phoenix host.
 * Usage: phoenicia <path-to-liblibdiscord_wasm_host.so>
 */
#include "host/host_main.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    const char *so_path;

    if (argc < 2) {
        fprintf(stderr, "Usage: %s <path-to-host.so>\n", argv[0]);
        fprintf(stderr, "       %s --mock          (login flow)\n", argv[0]);
        fprintf(stderr, "       %s --mock-chat     (full chat flow)\n", argv[0]);
        return 1;
    }
    so_path = argv[1];

    return phoenix_host_main(so_path);
}
