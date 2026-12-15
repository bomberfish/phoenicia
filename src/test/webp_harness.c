/*
 * Desktop check of webp_decode.c: decodes a WebP file and writes what came
 * out as a PAM (RGBA), to compare with dwebp -pam.
 *
 *   cc -Ithird_party/libwebp -Isrc/platform src/test/webp_harness.c \
 *      src/platform/webp_decode.c third_party/libwebp/src/{dec,demux,dsp,utils}/*.c -lpthread -o /tmp/wh
 *   /tmp/wh in.webp out.pam [width]
 */
#include "webp_decode.h"

#include <stdio.h>
#include <stdlib.h>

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
