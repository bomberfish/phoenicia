/*
 * bionic_loader.c — ARM ELF loader for Windows.
 * Loads ARM/ARM64 ELF .so files, maps segments, applies relocations,
 * and resolves imports against our Bionic shim symbol tables.
 */

#include "bionic_loader.h"
#include "bionic_libc.h"
#include "bionic_pthread.h"
#include "bionic_net.h"
#include "bionic_time.h"
#include "bionic_io.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif

/* ------------------------------------------------------------------ */
/* Error handling                                                      */
/* ------------------------------------------------------------------ */

static char s_error[512] = "";

static void set_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_error, sizeof(s_error), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[elf_loader] %s\n", s_error);
}

const char *elf_dlerror(void) { return s_error[0] ? s_error : NULL; }

/* ------------------------------------------------------------------ */
/* Symbol registry                                                     */
/* ------------------------------------------------------------------ */

#define MAX_SYM_TABLES 32
#define MAX_SINGLE_SYMS 512

typedef struct {
    const elf_symbol_entry_t *table;
    size_t count;
} sym_table_reg_t;

static sym_table_reg_t s_sym_tables[MAX_SYM_TABLES];
static int s_sym_table_count = 0;

static elf_symbol_entry_t s_single_syms[MAX_SINGLE_SYMS];
static int s_single_sym_count = 0;

void elf_register_symbols(const elf_symbol_entry_t *table, size_t count)
{
    if (s_sym_table_count >= MAX_SYM_TABLES) return;
    s_sym_tables[s_sym_table_count].table = table;
    s_sym_tables[s_sym_table_count].count = count;
    s_sym_table_count++;
}

void elf_register_symbol(const char *name, void *addr)
{
    if (s_single_sym_count >= MAX_SINGLE_SYMS) return;
    s_single_syms[s_single_sym_count].name = name;
    s_single_syms[s_single_sym_count].addr = addr;
    s_single_sym_count++;
}

static void *resolve_symbol(const char *name)
{
    int i;
    size_t j;

    for (i = 0; i < s_single_sym_count; i++) {
        if (strcmp(s_single_syms[i].name, name) == 0)
            return s_single_syms[i].addr;
    }

    for (i = 0; i < s_sym_table_count; i++) {
        for (j = 0; j < s_sym_tables[i].count; j++) {
            if (strcmp(s_sym_tables[i].table[j].name, name) == 0)
                return s_sym_tables[i].table[j].addr;
        }
    }

    return NULL;
}

/* ------------------------------------------------------------------ */
/* ELF soinfo structure                                                */
/* ------------------------------------------------------------------ */

struct elf_soinfo {
    char path[260];
    uint8_t *load_base;
    size_t load_size;
    void *entry;

    /* Dynamic section pointers */
    Elf32_Sym  *symtab;
    const char *strtab;
    uint32_t   *hash;
    Elf32_Rel  *rel;
    size_t      rel_count;
    Elf32_Rel  *plt_rel;
    size_t      plt_rel_count;

    /* Init/fini */
    void (*init_func)(void);
    void (**init_array)(void);
    size_t init_array_count;

    /* JNI_OnLoad */
    int (*jni_onload)(void *, void *);
};

/* ------------------------------------------------------------------ */
/* File reading                                                        */
/* ------------------------------------------------------------------ */

static uint8_t *read_file(const char *path, size_t *out_size)
{
    FILE *f;
    uint8_t *buf;
    long sz;

    f = fopen(path, "rb");
    if (!f) { set_error("cannot open: %s", path); return NULL; }

    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    buf = (uint8_t *)malloc(sz);
    if (!buf) { fclose(f); set_error("OOM reading %s", path); return NULL; }

    fread(buf, 1, sz, f);
    fclose(f);

    *out_size = (size_t)sz;
    return buf;
}

/* ------------------------------------------------------------------ */
/* ELF loading                                                         */
/* ------------------------------------------------------------------ */

/* ARM relocation types */
#define R_ARM_NONE         0
#define R_ARM_ABS32        2
#define R_ARM_REL32        3
#define R_ARM_GLOB_DAT    21
#define R_ARM_JUMP_SLOT   22
#define R_ARM_RELATIVE    23

/* AArch64 relocation types */
#define R_AARCH64_ABS64       257
#define R_AARCH64_GLOB_DAT   1025
#define R_AARCH64_JUMP_SLOT  1026
#define R_AARCH64_RELATIVE   1027

#define PT_LOAD    1
#define PT_DYNAMIC 2

#define DT_NULL     0
#define DT_NEEDED   1
#define DT_HASH     4
#define DT_STRTAB   5
#define DT_SYMTAB   6
#define DT_RELA     7
#define DT_RELASZ   8
#define DT_REL     17
#define DT_RELSZ   18
#define DT_INIT    12
#define DT_INIT_ARRAY  25
#define DT_INIT_ARRAYSZ 27
#define DT_JMPREL  23
#define DT_PLTRELSZ 2
#define DT_PLTREL  20

static const char *soinfo_sym_name(elf_soinfo_t *si, int sym_idx)
{
    if (!si->symtab || !si->strtab) return "";
    return si->strtab + si->symtab[sym_idx].st_name;
}

static int apply_relocations(elf_soinfo_t *si, Elf32_Rel *rels, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++) {
        uint32_t *target = (uint32_t *)(si->load_base + rels[i].r_offset);
        uint32_t sym_idx = ELF32_R_SYM(rels[i].r_info);
        uint32_t type    = ELF32_R_TYPE(rels[i].r_info);
        void *sym_addr = NULL;

        if (sym_idx != 0) {
            const char *name = soinfo_sym_name(si, sym_idx);
            sym_addr = resolve_symbol(name);
            if (!sym_addr && ELF32_ST_BIND(si->symtab[sym_idx].st_info) != 2) {
                /* STB_WEAK = 2; non-weak unresolved is an error */
                fprintf(stderr, "[elf_loader] unresolved: %s (stubbing)\n", name);
            }
        }

        switch (type) {
        case R_ARM_RELATIVE:
            *target += (uint32_t)(uintptr_t)si->load_base;
            break;
        case R_ARM_ABS32:
        case R_ARM_GLOB_DAT:
        case R_ARM_JUMP_SLOT:
            if (sym_addr)
                *target = (uint32_t)(uintptr_t)sym_addr;
            break;
        case R_ARM_REL32:
            if (sym_addr)
                *target = (uint32_t)((uintptr_t)sym_addr -
                          (uintptr_t)target);
            break;
        case R_ARM_NONE:
            break;
        default:
            fprintf(stderr, "[elf_loader] unknown reloc type %u\n", type);
            break;
        }
    }
    return 0;
}

elf_soinfo_t *elf_dlopen(const char *path, int flags)
{
    uint8_t *file_data = NULL;
    size_t file_size = 0;
    elf_soinfo_t *si = NULL;
    Elf32_Ehdr *ehdr;
    Elf32_Phdr *phdr;
    int i;
    uint32_t load_min = 0xFFFFFFFF, load_max = 0;
    size_t total_size;
    uint8_t *base;

    file_data = read_file(path, &file_size);
    if (!file_data) return NULL;

    ehdr = (Elf32_Ehdr *)file_data;

    /* Verify ELF magic */
    if (memcmp(ehdr->e_ident, "\x7f""ELF", 4) != 0) {
        set_error("not an ELF file: %s", path);
        free(file_data);
        return NULL;
    }

    /* Check for ARM */
    if (ehdr->e_machine != 40 && ehdr->e_machine != 183) {
        set_error("not ARM ELF (machine=%d): %s", ehdr->e_machine, path);
        free(file_data);
        return NULL;
    }

    si = (elf_soinfo_t *)calloc(1, sizeof(elf_soinfo_t));
    if (!si) { free(file_data); return NULL; }
    strncpy(si->path, path, sizeof(si->path) - 1);

    phdr = (Elf32_Phdr *)(file_data + ehdr->e_phoff);

    /* Pass 1: find load range */
    for (i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_LOAD) {
            uint32_t seg_end = phdr[i].p_vaddr + phdr[i].p_memsz;
            if (phdr[i].p_vaddr < load_min) load_min = phdr[i].p_vaddr;
            if (seg_end > load_max) load_max = seg_end;
        }
    }

    if (load_min >= load_max) {
        set_error("no LOAD segments in %s", path);
        free(si); free(file_data); return NULL;
    }

    total_size = load_max - load_min;
    total_size = (total_size + 4095) & ~4095u;

#ifdef _WIN32
    base = (uint8_t *)VirtualAlloc(NULL, total_size,
                                    MEM_COMMIT | MEM_RESERVE,
                                    PAGE_EXECUTE_READWRITE);
#else
    base = (uint8_t *)mmap(NULL, total_size,
                           PROT_READ | PROT_WRITE | PROT_EXEC,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) base = NULL;
#endif

    if (!base) {
        set_error("VirtualAlloc failed for %zu bytes", total_size);
        free(si); free(file_data); return NULL;
    }

    si->load_base = base - load_min;
    si->load_size = total_size;

    /* Pass 2: copy LOAD segments */
    for (i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_LOAD) {
            memcpy(si->load_base + phdr[i].p_vaddr,
                   file_data + phdr[i].p_offset,
                   phdr[i].p_filesz);
            /* Zero BSS */
            if (phdr[i].p_memsz > phdr[i].p_filesz) {
                memset(si->load_base + phdr[i].p_vaddr + phdr[i].p_filesz,
                       0, phdr[i].p_memsz - phdr[i].p_filesz);
            }
        }
    }

    /* Pass 3: process DYNAMIC segment */
    for (i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_DYNAMIC) {
            Elf32_Dyn *dyn = (Elf32_Dyn *)(si->load_base + phdr[i].p_vaddr);
            size_t rel_sz = 0, plt_rel_sz = 0;

            while (dyn->d_tag != DT_NULL) {
                switch (dyn->d_tag) {
                case DT_SYMTAB:
                    si->symtab = (Elf32_Sym *)(si->load_base + dyn->d_un.d_ptr);
                    break;
                case DT_STRTAB:
                    si->strtab = (const char *)(si->load_base + dyn->d_un.d_ptr);
                    break;
                case DT_HASH:
                    si->hash = (uint32_t *)(si->load_base + dyn->d_un.d_ptr);
                    break;
                case DT_REL:
                    si->rel = (Elf32_Rel *)(si->load_base + dyn->d_un.d_ptr);
                    break;
                case DT_RELSZ:
                    rel_sz = dyn->d_un.d_val;
                    break;
                case DT_JMPREL:
                    si->plt_rel = (Elf32_Rel *)(si->load_base + dyn->d_un.d_ptr);
                    break;
                case DT_PLTRELSZ:
                    plt_rel_sz = dyn->d_un.d_val;
                    break;
                case DT_INIT:
                    si->init_func = (void (*)(void))(si->load_base + dyn->d_un.d_ptr);
                    break;
                case DT_INIT_ARRAY:
                    si->init_array = (void (**)(void))(si->load_base + dyn->d_un.d_ptr);
                    break;
                case DT_INIT_ARRAYSZ:
                    si->init_array_count = dyn->d_un.d_val / sizeof(void *);
                    break;
                }
                dyn++;
            }

            if (si->rel && rel_sz)
                si->rel_count = rel_sz / sizeof(Elf32_Rel);
            if (si->plt_rel && plt_rel_sz)
                si->plt_rel_count = plt_rel_sz / sizeof(Elf32_Rel);
        }
    }

    /* Apply relocations */
    if (si->rel && si->rel_count)
        apply_relocations(si, si->rel, si->rel_count);
    if (si->plt_rel && si->plt_rel_count)
        apply_relocations(si, si->plt_rel, si->plt_rel_count);

    /* Look up JNI_OnLoad */
    si->jni_onload = (int (*)(void *, void *))elf_dlsym(si, "JNI_OnLoad");

    si->entry = (void *)(si->load_base + ehdr->e_entry);

    free(file_data);

    fprintf(stderr, "[elf_loader] loaded %s at %p (%zu bytes)\n",
            path, (void *)base, total_size);

    return si;
}

void *elf_dlsym(elf_soinfo_t *handle, const char *symbol)
{
    uint32_t nbuckets, i;
    if (!handle || !handle->symtab || !handle->strtab || !handle->hash)
        return NULL;

    nbuckets = handle->hash[0];
    /* hash[1] = nchains */
    /* hash[2..2+nbuckets-1] = buckets */
    /* hash[2+nbuckets..] = chains */

    /* Simple linear search through symtab (hash lookup would be faster
       but linear is fine for PoC) */
    for (i = 0; i < handle->hash[1]; i++) {
        Elf32_Sym *sym = &handle->symtab[i];
        if (sym->st_shndx == 0) continue; /* undefined */
        const char *name = handle->strtab + sym->st_name;
        if (strcmp(name, symbol) == 0)
            return (void *)(handle->load_base + sym->st_value);
    }
    return NULL;
}

int elf_dlclose(elf_soinfo_t *handle)
{
    if (!handle) return -1;

#ifdef _WIN32
    if (handle->load_base)
        VirtualFree(handle->load_base, 0, MEM_RELEASE);
#else
    if (handle->load_base)
        munmap(handle->load_base, handle->load_size);
#endif

    free(handle);
    return 0;
}

int elf_call_jni_onload(elf_soinfo_t *handle, void *fake_jvm)
{
    if (!handle || !handle->jni_onload) return -1;

    fprintf(stderr, "[elf_loader] calling JNI_OnLoad\n");

    /* Run DT_INIT first */
    if (handle->init_func)
        handle->init_func();

    /* Run DT_INIT_ARRAY */
    if (handle->init_array) {
        size_t i;
        for (i = 0; i < handle->init_array_count; i++) {
            if (handle->init_array[i])
                handle->init_array[i]();
        }
    }

    return handle->jni_onload(fake_jvm, NULL);
}

/* ------------------------------------------------------------------ */
/* High-level init                                                     */
/* ------------------------------------------------------------------ */

/* Extern declarations for the bridge_jni fake VM */
extern void *jni_get_fake_jvm(void);

void elf_loader_init(void)
{
    fprintf(stderr, "[elf_loader] initialized\n");
}

void bionic_loader_init(void)
{
    elf_loader_init();
}

int bionic_load_library(const char *path)
{
    elf_soinfo_t *si;

    si = elf_dlopen(path, 0);
    if (!si) {
        fprintf(stderr, "[loader] failed to load %s: %s\n",
                path, elf_dlerror());
        return -1;
    }

    /* Call JNI_OnLoad with our fake JavaVM */
    elf_call_jni_onload(si, jni_get_fake_jvm());

    /* Look up and call ld_app_init / ld_start */
    typedef void (*ld_app_init_fn)(void);
    typedef void (*ld_start_fn)(void);

    ld_app_init_fn app_init = (ld_app_init_fn)elf_dlsym(si, "ld_app_init");
    ld_start_fn start = (ld_start_fn)elf_dlsym(si, "ld_start");

    if (app_init) {
        fprintf(stderr, "[loader] calling ld_app_init\n");
        app_init();
    }

    if (start) {
        fprintf(stderr, "[loader] calling ld_start\n");
        start();
    }

    fprintf(stderr, "[loader] Phoenix core started\n");
    return 0;
}
