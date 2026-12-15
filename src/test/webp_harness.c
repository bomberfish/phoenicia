/*
 * Desktop check of webp_decode.c: decodes a WebP file and writes what came
 * out as a PAM (RGBA), to compare with dwebp -pam.
 *
 *   cc -O2 -Ithird_party/libwebp -Isrc/platform src/test/webp_harness.c \
 *      src/platform/webp_decode.c (every .c under third_party/libwebp/src) -o /tmp/wh
 *   /tmp/wh in.webp out.pam [width]
 *   /tmp/wh in.webp out.bmp width bmp [height]   (phx_webp_decode_bmp: the BMP itself)
 */
#include "webp_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *alloc_bmp(void *ctx, size_t size)
{
    return (uint8_t *)(*(void **)ctx = malloc(size));
}

int main(int argc, char **argv)
{
    FILE *f;
    long n;
    uint8_t *data, *px;
    int w = 0, h = 0, i;
    if (argc < 3 || !(f = fopen(argv[1], "rb"))) return 2;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) return 2;
    fclose(f);
    if (argc > 4 && strcmp(argv[4], "bmp") == 0) {
        void *mem = NULL;
        int alpha = 0;
        size_t size = phx_webp_decode_bmp(data, (size_t)n, atoi(argv[3]), argc > 5 ? atoi(argv[5]) : 0, alloc_bmp, &mem, &w, &h, &alpha);
        if (!size) { printf("%s: did not decode\n", argv[1]); free(mem); return 1; }
        printf("%s: %dx%d BMP, %zu bytes, alpha %d\n", argv[1], w, h, size, alpha);
        f = fopen(argv[2], "wb");
        fwrite(mem, 1, size, f);
        fclose(f);
        free(mem);
        return 0;
    }
    px = phx_webp_decode(data, (size_t)n, argc > 3 ? atoi(argv[3]) : 0, &w, &h);
    if (!px) { printf("%s: did not decode\n", argv[1]); return 1; }
    printf("%s: %dx%d\n", argv[1], w, h);
    f = fopen(argv[2], "wb");
    fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", w, h);
    for (i = 0; i < w * h; i++) {       /* BGRA to RGBA */
        uint8_t q[4] = { px[i * 4 + 2], px[i * 4 + 1], px[i * 4 + 0], px[i * 4 + 3] };
        fwrite(q, 1, 4, f);
    }
    fclose(f);
    phx_webp_free(px);
    return 0;
}
