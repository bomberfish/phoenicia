/*
 * Desktop check of guest_check.c: lays a libapp.so out as the loader would
 * (each PT_LOAD at its address) and runs the table check on it.  Pointers
 * in the file are R_ARM_RELATIVE addends, the unrelocated addresses, so the
 * image counts from 0.
 *
 *   cc -Isrc/host src/test/guest_check_harness.c src/host/guest_check.c -o /tmp/gch
 *   /tmp/gch libapp.so
 */
#include "guest_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void host_log(const char *msg) { printf("%s\n", msg); }

int main(int argc, char **argv)
{
    FILE *f;
    long n;
    uint8_t *file, *img;
    uint32_t phoff, minva = 0xFFFFFFFFu, maxva = 0;
    uint16_t phnum;
    int i, r;
    if (argc != 2 || !(f = fopen(argv[1], "rb"))) return 2;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    file = malloc((size_t)n);
    if (!file || fread(file, 1, (size_t)n, f) != (size_t)n) return 2;
    fclose(f);
    memcpy(&phoff, file + 28, 4);
    memcpy(&phnum, file + 44, 2);
    for (i = 0; i < phnum; i++) {
        uint32_t ph[8];
        memcpy(ph, file + phoff + 32 * i, 32);
        if (ph[0] != 1) continue;
        if (ph[2] < minva) minva = ph[2];
        if (ph[2] + ph[5] > maxva) maxva = ph[2] + ph[5];
    }
    img = calloc(1, maxva - minva);
    for (i = 0; i < phnum; i++) {
        uint32_t ph[8];
        memcpy(ph, file + phoff + 32 * i, 32);
        if (ph[0] == 1) memcpy(img + ph[2] - minva, file + ph[1], ph[4]);
    }
    r = guest_check_tables(img, maxva - minva, minva);
    printf("returned %d; knows 1 (Access) %d, 64 (Access.signIn) %d, 6402 %d, 60000 %d\n", r,
           guest_knows_id(1), guest_knows_id(64), guest_knows_id(6402), guest_knows_id(60000));
    return 0;
}
