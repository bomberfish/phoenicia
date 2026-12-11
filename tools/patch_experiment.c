/*
 * patch_experiment.c -- Binary patcher for Phoenix experiment eligibility.
 *
 * Finds the experiment evaluator function in an ARM32 ELF .so and
 * overwrites its entry with `movs r0, #1; bx lr` so it always
 * returns true (Some(true) in Rust = 1 in r0).
 *
 * Algorithm (matches DiscordPhoenixPatcher):
 *   1. Parse ELF32 sections: .text, .rodata, .ARM.exidx
 *   2. Find experiment string in .rodata
 *   3. Find data-segment slots: ptr-to-string + u32 length
 *   4. Follow one level of pointer indirection
 *   5. Scan .text for Thumb LDR+ADD PC references to slots
 *   6. Use .ARM.exidx to find function boundaries
 *   7. Verify instruction path from entry to reference
 *   8. Patch function entry with return-true stub
 *
 * Usage: patch_experiment <input.so> <output.so>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ---- Helpers ---- */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static int32_t rds32(const uint8_t *p) { return (int32_t)rd32(p); }

typedef struct {
    uint32_t address;
    uint32_t offset;
    uint32_t size;
    int executable;
} LoadSeg;

typedef struct {
    const char *name;
    uint32_t type;
    uint32_t flags;
    uint32_t address;
    uint32_t offset;
    uint32_t size;
} Section;

typedef struct {
    uint32_t address;
    const uint8_t *bytes;
    uint32_t size;
} Mapped;

/* ---- ELF parsing ---- */

static int parse_elf32(const uint8_t *buf, size_t len,
                       LoadSeg **loads_out, int *nloads_out,
                       Section **sects_out, int *nsects_out)
{
    uint32_t ph_off, ph_stride, ph_count;
    uint32_t sh_off, sh_stride, sh_count, sh_names_idx;
    int i, nloads = 0;
    LoadSeg *loads;
    Section *sects;

    if (len < 52) return -1;
    if (buf[0] != 0x7f || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F')
        return -1;
    if (buf[4] != 1 || buf[5] != 1 || buf[6] != 1) return -1; /* 32-bit LE ELFv1 */
    if (rd16(buf + 16) != 3) return -1; /* ET_DYN */
    if (rd16(buf + 18) != 0x28) return -1; /* EM_ARM */

    ph_off = rd32(buf + 28);
    ph_stride = rd16(buf + 42);
    ph_count = rd16(buf + 44);
    sh_off = rd32(buf + 32);
    sh_stride = rd16(buf + 46);
    sh_count = rd16(buf + 48);
    sh_names_idx = rd16(buf + 50);

    loads = (LoadSeg *)calloc(ph_count, sizeof(LoadSeg));
    for (i = 0; i < (int)ph_count; i++) {
        uint32_t h = ph_off + i * ph_stride;
        if (h + 32 > len) continue;
        if (rd32(buf + h) != 1) continue; /* PT_LOAD */
        loads[nloads].offset = rd32(buf + h + 4);
        loads[nloads].address = rd32(buf + h + 8);
        loads[nloads].size = rd32(buf + h + 16);
        loads[nloads].executable = (rd32(buf + h + 24) & 1) != 0;
        nloads++;
    }

    if (sh_names_idx >= sh_count || !sh_off) {
        free(loads);
        return -1;
    }

    sects = (Section *)calloc(sh_count, sizeof(Section));
    {
        uint32_t nh = sh_off + sh_names_idx * sh_stride;
        uint32_t names_off, names_size;
        const uint8_t *names;

        if (nh + 40 > len) { free(loads); free(sects); return -1; }
        names_off = rd32(buf + nh + 16);
        names_size = rd32(buf + nh + 20);
        if (names_off + names_size > len) { free(loads); free(sects); return -1; }
        names = buf + names_off;

        for (i = 0; i < (int)sh_count; i++) {
            uint32_t h = sh_off + i * sh_stride;
            uint32_t nidx;
            if (h + 40 > len) continue;
            nidx = rd32(buf + h);
            sects[i].name = (nidx < names_size) ? (const char *)(names + nidx) : "";
            sects[i].type = rd32(buf + h + 4);
            sects[i].flags = rd32(buf + h + 8);
            sects[i].address = rd32(buf + h + 12);
            sects[i].offset = rd32(buf + h + 16);
            sects[i].size = rd32(buf + h + 20);
        }
    }

    *loads_out = loads;
    *nloads_out = nloads;
    *sects_out = sects;
    *nsects_out = (int)sh_count;
    return 0;
}

static int find_section(const Section *sects, int nsects, const char *name, Mapped *out,
                        const uint8_t *buf, const LoadSeg *loads, int nloads, int require_exec)
{
    int i, j;
    for (i = 0; i < nsects; i++) {
        if (strcmp(sects[i].name, name) != 0) continue;
        if ((sects[i].flags & 2) == 0) continue; /* SHF_ALLOC */
        if (require_exec && ((sects[i].flags & 4) == 0 || sects[i].type != 1)) continue;

        for (j = 0; j < nloads; j++) {
            int64_t delta = (int64_t)sects[i].offset - loads[j].offset;
            if (delta < 0 || (uint32_t)delta > loads[j].size - sects[i].size)
                continue;
            if ((uint32_t)delta != sects[i].address - loads[j].address)
                continue;
            if (require_exec && !loads[j].executable)
                continue;
            out->address = sects[i].address;
            out->bytes = buf + sects[i].offset;
            out->size = sects[i].size;
            return 0;
        }
    }
    return -1;
}

/* ---- Experiment slot finding ---- */

typedef struct { uint32_t *addrs; int count; int cap; } AddrSet;

static void aset_init(AddrSet *s) { s->addrs = NULL; s->count = 0; s->cap = 0; }
static void aset_free(AddrSet *s) { free(s->addrs); }

static int aset_has(const AddrSet *s, uint32_t addr)
{
    int i;
    for (i = 0; i < s->count; i++)
        if (s->addrs[i] == addr) return 1;
    return 0;
}

static void aset_add(AddrSet *s, uint32_t addr)
{
    if (aset_has(s, addr)) return;
    if (s->count >= s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->addrs = (uint32_t *)realloc(s->addrs, s->cap * sizeof(uint32_t));
    }
    s->addrs[s->count++] = addr;
}

static int find_experiment_slots(const uint8_t *buf, size_t len,
                                 const LoadSeg *loads, int nloads,
                                 const Mapped *rodata,
                                 const char *experiment,
                                 AddrSet *slots)
{
    size_t explen = strlen(experiment);
    AddrSet strings;
    int i, j;

    aset_init(&strings);

    /* Find string in .rodata */
    for (i = 0; i <= (int)(rodata->size - explen); i++) {
        if (memcmp(rodata->bytes + i, experiment, explen) == 0)
            aset_add(&strings, rodata->address + i);
    }
    if (strings.count == 0) {
        aset_free(&strings);
        return -1;
    }

    /* Scan data segments for (ptr, len) pairs */
    for (i = 0; i < nloads; i++) {
        uint32_t seg_addr, seg_off;
        const uint8_t *seg_data;
        uint32_t seg_size;

        if (loads[i].executable) continue;
        seg_addr = loads[i].address;
        seg_off = loads[i].offset;
        seg_size = loads[i].size;
        if (seg_off + seg_size > len) continue;
        seg_data = buf + seg_off;

        for (j = 0; j <= (int)(seg_size - 8); j += 4) {
            uint32_t ptr = rd32(seg_data + j);
            uint32_t slen = rd32(seg_data + j + 4);
            if (slen == (uint32_t)explen && aset_has(&strings, ptr))
                aset_add(slots, seg_addr + j);
        }
    }

    /* Follow one level of pointer indirection */
    {
        AddrSet defs;
        int k;
        aset_init(&defs);
        for (k = 0; k < slots->count; k++)
            aset_add(&defs, slots->addrs[k]);

        for (i = 0; i < nloads; i++) {
            uint32_t seg_addr, seg_off, seg_size;
            const uint8_t *seg_data;
            if (loads[i].executable) continue;
            seg_addr = loads[i].address;
            seg_off = loads[i].offset;
            seg_size = loads[i].size;
            if (seg_off + seg_size > len) continue;
            seg_data = buf + seg_off;

            for (j = 0; j <= (int)(seg_size - 4); j += 4) {
                uint32_t ptr = rd32(seg_data + j);
                if (aset_has(&defs, ptr))
                    aset_add(slots, seg_addr + j);
            }
        }
        aset_free(&defs);
    }

    aset_free(&strings);
    return slots->count > 0 ? 0 : -1;
}

/* ---- Thumb reference scanning ---- */

typedef struct { uint32_t start; uint32_t end; } CodeRange;
typedef struct { CodeRange *refs; int count; int cap; } RefList;

static void ref_add(RefList *l, uint32_t start, uint32_t end)
{
    if (l->count >= l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->refs = (CodeRange *)realloc(l->refs, l->cap * sizeof(CodeRange));
    }
    l->refs[l->count].start = start;
    l->refs[l->count].end = end;
    l->count++;
}

static int preserves_literal(uint16_t inst, int reg)
{
    if ((inst & 0xf800) == 0x9000) return 1; /* STR Rt, [SP, #imm] */
    if ((inst & 0xf800) == 0xa800 || (inst & 0xf800) == 0x2000)
        return ((inst >> 8) & 7) != reg;
    return 0;
}

static void find_thumb_references(const Mapped *text, const AddrSet *slots, RefList *refs)
{
    uint32_t off;
    const uint8_t *code = text->bytes;
    uint32_t code_len = text->size;

    for (off = 0; off + 2 <= code_len; off += 2) {
        uint16_t inst = rd16(code + off);
        int reg, disp, load_size;
        uint32_t pc, literal_off;
        int32_t displacement;
        uint16_t add_pc;
        uint32_t next;

        /* Detect PC-relative literal load */
        if ((inst & 0xf800) == 0x4800) {
            reg = (inst >> 8) & 7;
            disp = (inst & 0xff) * 4;
            load_size = 2;
        } else if ((inst & 0xff7f) == 0xf85f && off + 4 <= code_len) {
            uint16_t next_hw = rd16(code + off + 2);
            int imm = next_hw & 0xfff;
            reg = next_hw >> 12;
            disp = (inst & 0x80) ? imm : -imm;
            load_size = 4;
        } else {
            continue;
        }

        if (reg >= 13) continue;

        pc = text->address + off + 4;
        literal_off = (pc - (pc % 4) + disp) - text->address;
        if (literal_off + 4 > code_len) continue;

        displacement = rds32(code + literal_off);

        add_pc = 0x4478 | ((reg & 8) << 4) | (reg & 7);

        for (next = off + load_size; next + 2 <= code_len; next += 2) {
            uint16_t ni = rd16(code + next);
            if (ni == add_pc) {
                uint32_t target = text->address + next + 4 + displacement;
                if (aset_has(slots, target)) {
                    ref_add(refs, text->address + off, text->address + next + 2);
                }
                break;
            }
            if (!preserves_literal(ni, reg))
                break;
        }
    }
}

/* ---- .ARM.exidx function lookup ---- */

static int thumb_fallthrough_size(const uint8_t *code, uint32_t off, uint32_t end)
{
    uint16_t first;
    if (off + 2 > end) return 0;
    first = rd16(code + off);

    if (first >= 0xe800) {
        uint16_t second;
        int imm_data, lit_load, push;
        if (off + 4 > end) return 0;
        second = rd16(code + off + 2);
        imm_data = (first & 0xf800) == 0xf000 && second < 0x8000 && (second & 0x0f00) != 0x0f00;
        lit_load = (first & 0xff7f) == 0xf85f && second < 0xf000;
        push = first == 0xe92d && second < 0x8000;
        return (imm_data || lit_load || push) ? 4 : 0;
    }

    {
        int reg_data = (first & 0xfc00) == 0x4400 && first < 0x4700 && (first & 0x0087) != 0x0087;
        int memory = first >= 0x4800 && first < 0xb000;
        int adj_sp = (first & 0xff00) == 0xb000;
        int push = (first & 0xfe00) == 0xb400;
        return (first < 0x4400 || reg_data || memory || adj_sp || push) ? 2 : 0;
    }
}

static int reaches_reference(const uint8_t *code, uint32_t entry, uint32_t ref_start,
                             uint32_t code_size)
{
    uint32_t stack[256];
    uint8_t *visited;
    int sp = 0, found = 0;
    uint32_t range = ref_start - entry + 2;

    visited = (uint8_t *)calloc((range + 7) / 8, 1);
    stack[sp++] = entry;

    while (sp > 0 && !found) {
        uint32_t off = stack[--sp];
        uint16_t first;
        uint32_t idx;

        if (off == ref_start) { found = 1; break; }
        if (off < entry || off > ref_start) continue;
        idx = off - entry;
        if (visited[idx / 8] & (1 << (idx % 8))) continue;
        visited[idx / 8] |= (1 << (idx % 8));

        if (off + 2 > code_size) continue;
        first = rd16(code + off);

        if (first >= 0xd000 && first < 0xde00) {
            int32_t disp = ((int32_t)((int8_t)(first & 0xff))) * 2;
            if (sp < 255) stack[sp++] = off + 2;
            if (sp < 255) stack[sp++] = off + 4 + disp;
        } else if ((first & 0xff00) == 0xbf00 && (first & 15) != 0) {
            uint32_t next = off + 2;
            int mask = first & 15;
            while (mask && next < ref_start) {
                int sz = thumb_fallthrough_size(code, next, code_size);
                if (!sz) break;
                next += sz;
                mask = (mask << 1) & 15;
            }
            if (!mask && sp < 255) stack[sp++] = next;
        } else {
            int sz = thumb_fallthrough_size(code, off, code_size);
            if (sz && sp < 255) stack[sp++] = off + sz;
        }
    }

    free(visited);
    return found;
}

static int exidx_function_lookup(const Mapped *exidx, const Mapped *text,
                                 const CodeRange *ref, int patch_size,
                                 uint32_t *out_start)
{
    uint32_t count, low, high, entry_size = 8;
    uint32_t func_start, func_end;
    int idx;

    if (exidx->size % entry_size != 0) return -1;
    count = exidx->size / entry_size;

    /* Binary search for the function containing ref->start */
    low = 0; high = count;
    while (low < high) {
        uint32_t mid = (low + high) / 2;
        uint32_t e_off = mid * entry_size;
        int32_t disp = (rds32(exidx->bytes + e_off) << 1) >> 1;
        uint32_t start = exidx->address + e_off + disp;
        if (start <= ref->start)
            low = mid + 1;
        else
            high = mid;
    }

    idx = (int)low - 1;
    if (idx < 0) return -1;

    {
        uint32_t e_off = idx * entry_size;
        int32_t disp = (rds32(exidx->bytes + e_off) << 1) >> 1;
        func_start = exidx->address + e_off + disp;
    }

    if (idx + 1 < (int)count) {
        uint32_t e_off = (idx + 1) * entry_size;
        int32_t disp = (rds32(exidx->bytes + e_off) << 1) >> 1;
        func_end = exidx->address + e_off + disp;
    } else {
        func_end = text->address + text->size;
    }

    if (func_start < text->address || func_end > text->address + text->size)
        return -1;
    if (ref->start < func_start || ref->end > func_end)
        return -1;
    if (func_start + patch_size > func_end)
        return -1;

    /* Verify path from entry to reference */
    {
        uint32_t rel_entry = func_start - text->address;
        uint32_t rel_ref = ref->start - text->address;
        if (!reaches_reference(text->bytes, rel_entry, rel_ref, text->size))
            return -1;
    }

    *out_start = func_start - text->address;
    return 0;
}

/* ---- Main ---- */

static const char *experiments[] = {
    "2026-11-phoenix-app-access",
    "2026-12-phoenix-app-access-desktop",
    NULL
};

static const uint8_t return_true[] = { 0x01, 0x20, 0x70, 0x47 }; /* movs r0, #1; bx lr */

int main(int argc, char **argv)
{
    FILE *f;
    uint8_t *buf;
    long fsize;
    size_t len;
    LoadSeg *loads = NULL;
    Section *sects = NULL;
    int nloads, nsects;
    Mapped text_sec, rodata_sec, exidx_sec;
    int present = 0, patched = 0;
    const char **exp;

    if (argc < 3) {
        fprintf(stderr, "Usage: %s <input.so> <output.so>\n", argv[0]);
        return 1;
    }

    f = fopen(argv[1], "rb");
    if (!f) { perror("open input"); return 1; }
    fseek(f, 0, SEEK_END);
    fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (uint8_t *)malloc(fsize);
    len = fread(buf, 1, fsize, f);
    fclose(f);

    if (parse_elf32(buf, len, &loads, &nloads, &sects, &nsects) != 0) {
        fprintf(stderr, "Error: not a valid ARM32 ELF shared library\n");
        free(buf);
        return 1;
    }

    if (find_section(sects, nsects, ".text", &text_sec, buf, loads, nloads, 1) != 0) {
        fprintf(stderr, "Error: .text section not found\n");
        free(loads); free(sects); free(buf);
        return 1;
    }
    fprintf(stderr, ".text: addr=0x%08x size=0x%x\n", text_sec.address, text_sec.size);

    if (find_section(sects, nsects, ".rodata", &rodata_sec, buf, loads, nloads, 0) != 0) {
        fprintf(stderr, "Error: .rodata section not found\n");
        free(loads); free(sects); free(buf);
        return 1;
    }
    fprintf(stderr, ".rodata: addr=0x%08x size=0x%x\n", rodata_sec.address, rodata_sec.size);

    if (find_section(sects, nsects, ".ARM.exidx", &exidx_sec, buf, loads, nloads, 0) != 0) {
        fprintf(stderr, "Error: .ARM.exidx section not found\n");
        free(loads); free(sects); free(buf);
        return 1;
    }
    fprintf(stderr, ".ARM.exidx: addr=0x%08x size=0x%x (%u entries)\n",
            exidx_sec.address, exidx_sec.size, exidx_sec.size / 8);

    for (exp = experiments; *exp; exp++) {
        AddrSet slots;
        RefList refs;
        int i;

        aset_init(&slots);
        if (find_experiment_slots(buf, len, loads, nloads, &rodata_sec, *exp, &slots) != 0) {
            fprintf(stderr, "Experiment %s: not found (skipping)\n", *exp);
            aset_free(&slots);
            continue;
        }
        present = 1;
        fprintf(stderr, "Experiment %s: %d slot(s)\n", *exp, slots.count);

        refs.refs = NULL; refs.count = 0; refs.cap = 0;
        find_thumb_references(&text_sec, &slots, &refs);
        fprintf(stderr, "  %d code reference(s)\n", refs.count);

        for (i = 0; i < refs.count; i++) {
            uint32_t func_offset;
            if (exidx_function_lookup(&exidx_sec, &text_sec, &refs.refs[i],
                                       (int)sizeof(return_true), &func_offset) == 0) {
                uint32_t file_offset = text_sec.bytes - buf + func_offset;
                fprintf(stderr, "  PATCH: function at .text+0x%x (file offset 0x%x)\n",
                        func_offset, file_offset);
                memcpy(buf + file_offset, return_true, sizeof(return_true));
                patched++;
            } else {
                fprintf(stderr, "  SKIP: could not verify function for ref at 0x%x-0x%x\n",
                        refs.refs[i].start, refs.refs[i].end);
            }
        }

        free(refs.refs);
        aset_free(&slots);
    }

    if (!present) {
        fprintf(stderr, "Error: no Phoenix experiments found in binary\n");
        free(loads); free(sects); free(buf);
        return 1;
    }

    if (patched == 0) {
        fprintf(stderr, "Warning: experiments found but no evaluator functions patched\n");
    } else {
        fprintf(stderr, "Patched %d evaluator function(s)\n", patched);
    }

    f = fopen(argv[2], "wb");
    if (!f) { perror("open output"); free(loads); free(sects); free(buf); return 1; }
    fwrite(buf, 1, len, f);
    fclose(f);
    fprintf(stderr, "Wrote %s\n", argv[2]);

    free(loads);
    free(sects);
    free(buf);
    return patched > 0 ? 0 : 1;
}
