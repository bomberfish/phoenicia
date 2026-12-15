/*
 * Desktop check of the setup extraction: runs the store install against
 * local APK files through a counting random-access source, then resolves a
 * few drawables.
 *
 *   cc -O1 -Isrc/setup src/setup/test/setup_harness.c src/setup/apk_extract.c \
 *      src/setup/inflate.c src/setup/setup_fs.c src/setup/setup_install.c \
 *      src/setup/apk_assets.c -o /tmp/setup_harness
 *   /tmp/setup_harness <localdir> <apk>...
 */
#include "apk_extract.h"
#include "apk_assets.h"
#include "setup_install.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { FILE *f; int reads; uint64_t bytes; } Src;

static int rd(void *ctx, uint64_t off, uint32_t len, uint8_t *dst)
{
    Src *s = (Src *)ctx;
    s->reads++;
    s->bytes += len;
    if (fseeko(s->f, (off_t)off, SEEK_SET) || fread(dst, 1, len, s->f) != len) return -1;
    return 0;
}

static void lg(void *ctx, int level, const char *msg)
{
    (void)ctx;
    printf("%s %s\n", level == 2 ? "ERR " : level == 1 ? "WARN" : "    ", msg);
}

int main(int argc, char **argv)
{
    char store[600], path[700];
    SetupState st;
    ApkxSink sink;
    int i;
    float w, h;
    static const char *names[] = { "ic_mana_chat", "ic_mana_a", "rn_voice_airplay",
                                   "rn_gift_wumpus_box", "no_such_thing", NULL };

    if (argc < 3) return 2;
    snprintf(store, sizeof(store), "%s/discord/%s", argv[1], SETUP_BUILD);
    memset(&sink, 0, sizeof(sink));
    sink.log = lg;
    setup_state_load(store, &st);
    printf("state: base=%d density=%d (%s) libs=%d\n", st.base_done, st.density_done, st.density, st.libs_done);
    setup_reset_complete(store);
    for (i = 2; i < argc; i++) {
        Src s = { 0 };
        ApkxSource src;
        s.f = fopen(argv[i], "rb");
        if (!s.f) { perror(argv[i]); return 1; }
        fseeko(s.f, 0, SEEK_END);
        src.size = (uint64_t)ftello(s.f);
        src.read = rd;
        src.ctx = &s;
        printf("== %s (%llu bytes)\n", argv[i], (unsigned long long)src.size);
        if (setup_install_zip(&src, argv[i], &sink, store, 0, &st)) printf("install failed\n");
        printf("   %d reads, %.2f MB read\n", s.reads, s.bytes / 1048576.0);
        fclose(s.f);
    }
    printf("finish: %d\n", setup_finish(store, &st, "harness"));

    apk_assets_configure(argv[1], 2.0f);
    printf("ready=%d root=%s\n", apk_assets_ready(), apk_assets_root());
    for (i = 0; names[i]; i++) {
        int r = apk_assets_resolve_drawable(names[i], path, sizeof(path), &w, &h);
        printf("%s -> %d %s %g x %g\n", names[i], r, path, w, h);
    }
    apk_assets_configure(argv[1], 3.0f);
    apk_assets_resolve_drawable("ic_mana_chat", path, sizeof(path), &w, &h);
    printf("@3x ic_mana_chat -> %s\n", path);
    return 0;
}
