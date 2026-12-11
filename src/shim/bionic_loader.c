#include "msvc_compat.h"
/*
 * bionic_loader.c — ARM/ARM64 ELF loader for Windows.
 * Loads .so files, applies relocations, resolves symbols against shim tables.
 * Target: MSVC (VS2013), ARM/ARM64.
 */
#include "bionic_loader.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

extern void host_log(const char *msg);

/* WP8.1 memory-mapped file APIs — declared here because the phone SDK headers
 * don't always expose them through the standard windows.h path. */
#ifndef _MEMORYAPI_MMAP_DECL
#define _MEMORYAPI_MMAP_DECL
WINBASEAPI HANDLE WINAPI CreateFileMappingFromApp(
    HANDLE hFile, PSECURITY_ATTRIBUTES sa, ULONG flProtect,
    ULONG64 dwMaximumSize, PCWSTR lpName);
WINBASEAPI PVOID WINAPI MapViewOfFileFromApp(
    HANDLE hFileMappingObject, ULONG dwDesiredAccess,
    ULONG64 dwFileOffset, SIZE_T dwNumberOfBytesToMap);
WINBASEAPI BOOL WINAPI UnmapViewOfFile(LPCVOID lpBaseAddress);
#endif

#ifndef PAGE_EXECUTE_READWRITE
#define PAGE_EXECUTE_READWRITE 0x40
#endif

/* ========================================================================
 * ARM64 ELF structures (for aarch64 .so support)
 * ======================================================================== */

typedef uint64_t Elf64_Addr;
typedef uint16_t Elf64_Half;
typedef uint64_t Elf64_Off;
typedef int32_t  Elf64_Sword;
typedef int64_t  Elf64_Sxword;
typedef uint32_t Elf64_Word;
typedef uint64_t Elf64_Xword;

typedef struct {
    unsigned char e_ident[EI_NIDENT];
    Elf64_Half    e_type;
    Elf64_Half    e_machine;
    Elf64_Word    e_version;
    Elf64_Addr    e_entry;
    Elf64_Off     e_phoff;
    Elf64_Off     e_shoff;
    Elf64_Word    e_flags;
    Elf64_Half    e_ehsize;
    Elf64_Half    e_phentsize;
    Elf64_Half    e_phnum;
    Elf64_Half    e_shentsize;
    Elf64_Half    e_shnum;
    Elf64_Half    e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    Elf64_Word  p_type;
    Elf64_Word  p_flags;
    Elf64_Off   p_offset;
    Elf64_Addr  p_vaddr;
    Elf64_Addr  p_paddr;
    Elf64_Xword p_filesz;
    Elf64_Xword p_memsz;
    Elf64_Xword p_align;
} Elf64_Phdr;

typedef struct {
    Elf64_Word    st_name;
    unsigned char st_info;
    unsigned char st_other;
    Elf64_Half    st_shndx;
    Elf64_Addr    st_value;
    Elf64_Xword   st_size;
} Elf64_Sym;

typedef struct {
    Elf64_Addr    r_offset;
    Elf64_Xword   r_info;
    Elf64_Sxword  r_addend;
} Elf64_Rela;

typedef struct {
    Elf64_Sxword d_tag;
    union {
        Elf64_Xword d_val;
        Elf64_Addr  d_ptr;
    } d_un;
} Elf64_Dyn;

#define ELFCLASS64   2
#define EM_AARCH64   183

#define ELF64_R_SYM(info)   ((info) >> 32)
#define ELF64_R_TYPE(info)   ((Elf64_Word)(info))
#define ELF64_ST_BIND(info)  ((info) >> 4)
#define ELF64_ST_TYPE(info)  ((info) & 0xf)

/* ARM64 relocation types */
#define R_AARCH64_NONE         0
#define R_AARCH64_ABS64        257
#define R_AARCH64_GLOB_DAT     1025
#define R_AARCH64_JUMP_SLOT    1026
#define R_AARCH64_RELATIVE     1027
#define R_AARCH64_IRELATIVE    1032

/* ========================================================================
 * Symbol registry — host-provided symbols for resolution
 * ======================================================================== */

#define MAX_SYM_TABLES 32
#define MAX_SINGLE_SYMS 2048

static struct {
    const elf_symbol_entry_t *table;
    size_t count;
} g_sym_tables[MAX_SYM_TABLES];
static int g_sym_table_count;

static struct {
    const char *name;
    void       *addr;
} g_single_syms[MAX_SINGLE_SYMS];
static int g_single_sym_count;

static CRITICAL_SECTION g_loader_lock;
static char g_error_buf[512];

void elf_loader_init(void)
{
    InitializeCriticalSectionEx(&g_loader_lock, 0, 0);
    g_sym_table_count = 0;
    g_single_sym_count = 0;
    g_error_buf[0] = 0;
}

void elf_register_symbols(const elf_symbol_entry_t *table, size_t count)
{
    EnterCriticalSection(&g_loader_lock);
    if (g_sym_table_count < MAX_SYM_TABLES) {
        g_sym_tables[g_sym_table_count].table = table;
        g_sym_tables[g_sym_table_count].count = count;
        g_sym_table_count++;
    }
    LeaveCriticalSection(&g_loader_lock);
}

void elf_register_symbol(const char *name, void *addr)
{
    EnterCriticalSection(&g_loader_lock);
    if (g_single_sym_count < MAX_SINGLE_SYMS) {
        g_single_syms[g_single_sym_count].name = name;
        g_single_syms[g_single_sym_count].addr = addr;
        g_single_sym_count++;
    }
    LeaveCriticalSection(&g_loader_lock);
}

static void *resolve_symbol(const char *name)
{
    /* Check single symbol overrides first */
    for (int i = 0; i < g_single_sym_count; i++) {
        if (strcmp(g_single_syms[i].name, name) == 0)
            return g_single_syms[i].addr;
    }
    /* Check symbol tables */
    for (int i = 0; i < g_sym_table_count; i++) {
        for (size_t j = 0; j < g_sym_tables[i].count; j++) {
            if (strcmp(g_sym_tables[i].table[j].name, name) == 0)
                return g_sym_tables[i].table[j].addr;
        }
    }
    return NULL;
}

const char *elf_dlerror(void)
{
    return g_error_buf[0] ? g_error_buf : NULL;
}

static void set_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_error_buf, sizeof(g_error_buf), fmt, ap);
    va_end(ap);
}

/* ========================================================================
 * soinfo — per-loaded-library state
 * ======================================================================== */

#define MAX_LOADED 16

struct elf_soinfo {
    char           path[MAX_PATH];
    uint8_t       *base;         /* base of the mapped region */
    size_t         size;         /* total mapped size */
    int            is_64bit;

    /* 32-bit pointers (valid when !is_64bit) */
    Elf32_Dyn     *dynamic32;
    Elf32_Sym     *symtab32;
    const char    *strtab;
    size_t         strtab_size;
    Elf32_Rel     *rel;
    size_t         rel_count;
    Elf32_Rel     *plt_rel;
    size_t         plt_rel_count;
    uint32_t      *gnu_hash;
    uint32_t      *sysv_hash;
    Elf32_Addr     init_func;
    Elf32_Addr    *init_array;
    size_t         init_array_count;

    /* 64-bit pointers (valid when is_64bit) */
    Elf64_Dyn     *dynamic64;
    Elf64_Sym     *symtab64;
    Elf64_Rela    *rela;
    size_t         rela_count;
    Elf64_Rela    *plt_rela;
    size_t         plt_rela_count;
    Elf64_Addr     init_func64;
    Elf64_Addr    *init_array64;
    size_t         init_array64_count;

    int            ref_count;
};

static elf_soinfo_t g_loaded[MAX_LOADED];
static int g_loaded_count;

/* ========================================================================
 * File I/O helpers — memory-mapped for large files, malloc for small
 * ======================================================================== */

typedef struct {
    const uint8_t *data;
    size_t         size;
    HANDLE         file_handle;
    HANDLE         mapping_handle;
    int            is_mapped;    /* 1 = mmap'd, 0 = malloc'd */
} file_view_t;

static int file_view_open(file_view_t *fv, const char *path)
{
    wchar_t wpath[MAX_PATH];
    memset(fv, 0, sizeof(*fv));
    fv->file_handle = INVALID_HANDLE_VALUE;

    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH);

    CREATEFILE2_EXTENDED_PARAMETERS params;
    memset(&params, 0, sizeof(params));
    params.dwSize = sizeof(params);
    params.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;

    fv->file_handle = CreateFile2(wpath, GENERIC_READ, FILE_SHARE_READ,
                                  OPEN_EXISTING, &params);
    if (fv->file_handle == INVALID_HANDLE_VALUE) return -1;

    FILE_STANDARD_INFO info;
    if (!GetFileInformationByHandleEx(fv->file_handle, FileStandardInfo,
                                      &info, sizeof(info))) {
        CloseHandle(fv->file_handle);
        fv->file_handle = INVALID_HANDLE_VALUE;
        return -1;
    }

    fv->size = (size_t)info.EndOfFile.QuadPart;

    /* Try memory-mapped I/O first (no extra malloc, OS pages in on demand) */
    fv->mapping_handle = CreateFileMappingFromApp(
        fv->file_handle, NULL, PAGE_READONLY, 0, NULL);
    if (fv->mapping_handle) {
        fv->data = (const uint8_t *)MapViewOfFileFromApp(
            fv->mapping_handle, FILE_MAP_READ, 0, 0);
        if (fv->data) {
            fv->is_mapped = 1;
            return 0;
        }
        CloseHandle(fv->mapping_handle);
        fv->mapping_handle = NULL;
    }

    /* Fallback: malloc + ReadFile (small files, or if mmap not available) */
    {
        uint8_t *buf = (uint8_t*)malloc(fv->size);
        DWORD bytes_read;
        size_t total_read = 0;
        if (!buf) {
            CloseHandle(fv->file_handle);
            fv->file_handle = INVALID_HANDLE_VALUE;
            return -1;
        }
        while (total_read < fv->size) {
            DWORD chunk = (DWORD)((fv->size - total_read > 0x7FFFFFFF) ?
                                  0x7FFFFFFF : (fv->size - total_read));
            if (!ReadFile(fv->file_handle, buf + total_read, chunk,
                          &bytes_read, NULL) || bytes_read == 0) {
                free(buf);
                CloseHandle(fv->file_handle);
                fv->file_handle = INVALID_HANDLE_VALUE;
                return -1;
            }
            total_read += bytes_read;
        }
        fv->data = buf;
        fv->is_mapped = 0;
    }
    return 0;
}

static void file_view_close(file_view_t *fv)
{
    if (fv->is_mapped) {
        if (fv->data) UnmapViewOfFile((void*)fv->data);
        if (fv->mapping_handle) CloseHandle(fv->mapping_handle);
    } else {
        free((void*)fv->data);
    }
    if (fv->file_handle != INVALID_HANDLE_VALUE)
        CloseHandle(fv->file_handle);
    memset(fv, 0, sizeof(*fv));
    fv->file_handle = INVALID_HANDLE_VALUE;
}

/* ========================================================================
 * 32-bit ARM ELF loading
 * ======================================================================== */

/* Android packed relocations (SLEB128/LEB128 encoded) */
#define DT_ANDROID_REL   0x6000000f
#define DT_ANDROID_RELSZ 0x60000010

static int32_t read_sleb128(const uint8_t **pp, const uint8_t *end)
{
    int32_t result = 0;
    int shift = 0;
    uint8_t b;
    while (*pp < end) {
        b = *(*pp)++;
        result |= (int32_t)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) {
            if (shift < 32 && (b & 0x40))
                result |= -(1 << shift);
            break;
        }
    }
    return result;
}

static uint32_t g_reloc_applied = 0;
static uint32_t g_reloc_skipped = 0;

static void apply_one_reloc(elf_soinfo_t *si, uint32_t r_offset,
                            uint32_t r_info, Elf32_Addr min_vaddr)
{
    uint32_t type = ELF32_R_TYPE(r_info);
    uint32_t sym  = ELF32_R_SYM(r_info);
    uint32_t off_in_image = r_offset - min_vaddr;

    if (off_in_image >= si->size) {
        g_reloc_skipped++;
        return; /* out of bounds — skip */
    }
    uint32_t *target = (uint32_t*)(si->base + off_in_image);
    g_reloc_applied++;

    switch (type) {
    case R_ARM_RELATIVE:
        *target += (uint32_t)(uintptr_t)si->base - min_vaddr;
        break;
    case R_ARM_ABS32:
    case R_ARM_GLOB_DAT:
    case R_ARM_JUMP_SLOT: {
        const char *sym_name = si->strtab + si->symtab32[sym].st_name;
        void *resolved = resolve_symbol(sym_name);
        if (!resolved && ELF32_ST_BIND(si->symtab32[sym].st_info) != STB_WEAK) {
            OutputDebugStringA("ELF: unresolved: ");
            OutputDebugStringA(sym_name);
            OutputDebugStringA("\n");
        }
        *target = (uint32_t)(uintptr_t)(resolved ? resolved : (void*)0);
        break;
    }
    case R_ARM_REL32: {
        const char *sym_name = si->strtab + si->symtab32[sym].st_name;
        void *resolved = resolve_symbol(sym_name);
        if (resolved)
            *target = (uint32_t)((uintptr_t)resolved - (uintptr_t)target);
        break;
    }
    case R_ARM_NONE:
        break;
    default:
        break;
    }
}

static int apply_android_rel(elf_soinfo_t *si, const uint8_t *packed,
                             size_t packed_size, Elf32_Addr min_vaddr,
                             int is_rela)
{
    const uint8_t *p = packed;
    const uint8_t *end = packed + packed_size;
    uint32_t reloc_count = 0;

    /* Verify "APS2" signature */
    if (packed_size < 4 || p[0] != 'A' || p[1] != 'P' ||
        p[2] != 'S' || p[3] != '2') {
        set_error("Bad ANDROID_REL signature");
        return -1;
    }
    p += 4;

    reloc_count = (uint32_t)read_sleb128(&p, end);
    if (!reloc_count) return 0;

    {
        char lb[128];
        snprintf(lb, sizeof(lb), "[elf32] ANDROID_REL: %u relocations declared, rela=%d",
                 reloc_count, is_rela);
        host_log(lb);
    }
    g_reloc_applied = 0;
    g_reloc_skipped = 0;

    /*
     * APS2 format (AOSP bionic/linker/linker_reloc_iterators.h):
     * EVERY value in the stream is SLEB128, not ULEB128. Offset deltas
     * are signed and do go negative (e.g. when the packer starts a new
     * run of relocations at a lower address), so decoding them unsigned
     * sends r_offset far outside the image.
     *
     * Group header order is: size, flags, [offset_delta], [r_info],
     * [addend] -- offset delta comes BEFORE r_info.
     */
    uint32_t r_offset = (uint32_t)read_sleb128(&p, end);
    uint32_t r_info = 0;
    uint32_t groups_done = 0;
    uint32_t relocs_seen = 0;

    while (relocs_seen < reloc_count && p < end) {
        uint32_t group_size  = (uint32_t)read_sleb128(&p, end);
        uint32_t group_flags = (uint32_t)read_sleb128(&p, end);
        uint32_t grouped_by_info         = group_flags & 1;
        uint32_t grouped_by_offset_delta = group_flags & 2;
        uint32_t grouped_by_addend       = (is_rela) ? (group_flags & 4) : 0;
        uint32_t group_has_addend        = (is_rela) ? (group_flags & 8) : 0;

        uint32_t group_r_info = 0;
        uint32_t group_offset_delta = 0;
        uint32_t i;

        if (grouped_by_offset_delta)
            group_offset_delta = (uint32_t)read_sleb128(&p, end);
        if (grouped_by_info)
            group_r_info = (uint32_t)read_sleb128(&p, end);
        if (group_has_addend && grouped_by_addend)
            read_sleb128(&p, end);

        if (group_size >= 1000) {
            char lb[160];
            snprintf(lb, sizeof(lb), "[elf32] ANDROID_REL group %u: size=%u flags=0x%x pos=%u/%u r_offset=%08x",
                     groups_done, group_size, group_flags,
                     (unsigned)(p - packed), (unsigned)packed_size, r_offset);
            host_log(lb);
        }

        for (i = 0; i < group_size; i++) {
            if (grouped_by_offset_delta) {
                r_offset += group_offset_delta;
            } else {
                if (p >= end) break;
                r_offset += (uint32_t)read_sleb128(&p, end);
            }

            if (grouped_by_info) {
                r_info = group_r_info;
            } else {
                if (p >= end) break;
                r_info = (uint32_t)read_sleb128(&p, end);
            }

            if (group_has_addend && !grouped_by_addend)
                read_sleb128(&p, end);

            relocs_seen++;
            apply_one_reloc(si, r_offset, r_info, min_vaddr);
        }
        groups_done++;
        if (groups_done % 500 == 0) {
            char lb[128];
            snprintf(lb, sizeof(lb), "[elf32] ANDROID_REL progress: %u groups, %u relocs applied",
                     groups_done, g_reloc_applied);
            host_log(lb);
        }
    }
    {
        char lb[200];
        snprintf(lb, sizeof(lb), "[elf32] ANDROID_REL complete: %u groups, %u decoded, %u applied, %u skipped (out of bounds), declared %u, consumed %u/%u bytes",
                 groups_done, relocs_seen, g_reloc_applied, g_reloc_skipped,
                 reloc_count, (unsigned)(p - packed), (unsigned)packed_size);
        host_log(lb);
    }
    return 0;
}

static int load_elf32(elf_soinfo_t *si, const uint8_t *file_data, size_t file_size)
{
    const Elf32_Ehdr *ehdr = (const Elf32_Ehdr*)file_data;
    char lb[256];

    if (ehdr->e_machine != EM_ARM) {
        set_error("Not an ARM ELF (machine=%d)", ehdr->e_machine);
        return -1;
    }
    if (ehdr->e_type != ET_DYN) {
        set_error("Not a shared object (type=%d)", ehdr->e_type);
        return -1;
    }

    si->is_64bit = 0;

    /* Find load bounds */
    const Elf32_Phdr *phdr = (const Elf32_Phdr*)(file_data + ehdr->e_phoff);
    Elf32_Addr min_vaddr = 0xFFFFFFFF, max_vaddr = 0;

    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type != PT_LOAD) continue;
        if (phdr[i].p_vaddr < min_vaddr) min_vaddr = phdr[i].p_vaddr;
        Elf32_Addr end = phdr[i].p_vaddr + phdr[i].p_memsz;
        if (end > max_vaddr) max_vaddr = end;
    }

    /* Page-align */
    min_vaddr &= ~0xFFF;
    max_vaddr = (max_vaddr + 0xFFF) & ~0xFFF;
    si->size = max_vaddr - min_vaddr;

    snprintf(lb, sizeof(lb), "[elf32] need %u bytes (%u MB), vaddr=[%08x,%08x)",
             (unsigned)si->size, (unsigned)(si->size >> 20),
             (unsigned)min_vaddr, (unsigned)max_vaddr);
    host_log(lb);

    /* MEM_COMMIT already zeros pages — no memset needed */
    si->base = (uint8_t*)VirtualAlloc(NULL, si->size,
                                       MEM_COMMIT | MEM_RESERVE,
                                       PAGE_EXECUTE_READWRITE);
    if (!si->base) {
        snprintf(lb, sizeof(lb), "[elf32] VirtualAlloc FAILED for %u bytes, err=%u",
                 (unsigned)si->size, (unsigned)GetLastError());
        host_log(lb);
        set_error("VirtualAlloc failed for %u bytes", (unsigned)si->size);
        return -1;
    }
    snprintf(lb, sizeof(lb), "[elf32] VirtualAlloc OK at %p", (void*)si->base);
    host_log(lb);

    /* Load PT_LOAD segments */
    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type != PT_LOAD) continue;

        uint8_t *dest = si->base + (phdr[i].p_vaddr - min_vaddr);
        if (phdr[i].p_filesz > 0) {
            if (phdr[i].p_offset + phdr[i].p_filesz > file_size) {
                set_error("PT_LOAD segment extends past file end");
                return -1;
            }
            snprintf(lb, sizeof(lb), "[elf32] LOAD seg: off=%08x sz=%08x -> %p",
                     (unsigned)phdr[i].p_offset, (unsigned)phdr[i].p_filesz, (void*)dest);
            host_log(lb);
            memcpy(dest, file_data + phdr[i].p_offset, phdr[i].p_filesz);
        }
    }
    host_log("[elf32] segments loaded");

    /* Find PT_DYNAMIC */
    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_DYNAMIC) {
            si->dynamic32 = (Elf32_Dyn*)(si->base + (phdr[i].p_vaddr - min_vaddr));
            break;
        }
    }

    if (!si->dynamic32) {
        set_error("No PT_DYNAMIC segment");
        return -1;
    }

    /* Parse dynamic section */
    Elf32_Addr base_off = (Elf32_Addr)(uintptr_t)si->base - min_vaddr;
    size_t relsz = 0, pltrelsz = 0;
    int pltrel_type = 0;
    Elf32_Addr jmprel = 0, rel_addr = 0;
    Elf32_Addr init_array_addr = 0;
    size_t init_array_sz = 0;
    Elf32_Addr android_rel_addr = 0;
    size_t android_rel_sz = 0;

    for (Elf32_Dyn *d = si->dynamic32; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
        case DT_SYMTAB:
            si->symtab32 = (Elf32_Sym*)(d->d_un.d_ptr + base_off);
            break;
        case DT_STRTAB:
            si->strtab = (const char*)(d->d_un.d_ptr + base_off);
            break;
        case DT_STRSZ:
            si->strtab_size = d->d_un.d_val;
            break;
        case DT_REL:
            rel_addr = d->d_un.d_ptr;
            break;
        case DT_RELSZ:
            relsz = d->d_un.d_val;
            break;
        case DT_JMPREL:
            jmprel = d->d_un.d_ptr;
            break;
        case DT_PLTRELSZ:
            pltrelsz = d->d_un.d_val;
            break;
        case DT_PLTREL:
            pltrel_type = d->d_un.d_val;
            break;
        case DT_INIT:
            si->init_func = d->d_un.d_ptr + base_off;
            break;
        case DT_INIT_ARRAY:
            init_array_addr = d->d_un.d_ptr;
            break;
        case DT_INIT_ARRAYSZ:
            init_array_sz = d->d_un.d_val;
            break;
        case DT_HASH:
            si->sysv_hash = (uint32_t*)(d->d_un.d_ptr + base_off);
            break;
        case DT_GNU_HASH:
            si->gnu_hash = (uint32_t*)(d->d_un.d_ptr + base_off);
            break;
        case DT_ANDROID_REL:
            android_rel_addr = d->d_un.d_ptr;
            break;
        case DT_ANDROID_RELSZ:
            android_rel_sz = d->d_un.d_val;
            break;
        }
    }
    host_log("[elf32] dynamic parsed");

    if (rel_addr) {
        si->rel = (Elf32_Rel*)(rel_addr + base_off);
        si->rel_count = relsz / sizeof(Elf32_Rel);
    }
    if (jmprel && pltrel_type == DT_REL) {
        si->plt_rel = (Elf32_Rel*)(jmprel + base_off);
        si->plt_rel_count = pltrelsz / sizeof(Elf32_Rel);
    }
    if (init_array_addr && init_array_sz) {
        si->init_array = (Elf32_Addr*)(init_array_addr + base_off);
        si->init_array_count = init_array_sz / sizeof(Elf32_Addr);
    }

    /* Apply standard relocations */
    snprintf(lb, sizeof(lb), "[elf32] relocs: rel=%u plt=%u android=%u",
             (unsigned)si->rel_count, (unsigned)si->plt_rel_count,
             (unsigned)android_rel_sz);
    host_log(lb);

    for (size_t i = 0; i < si->rel_count; i++) {
        apply_one_reloc(si, si->rel[i].r_offset, si->rel[i].r_info, min_vaddr);
    }
    host_log("[elf32] standard relocs done");

    /* Apply PLT relocations */
    for (size_t i = 0; i < si->plt_rel_count; i++) {
        uint32_t type = ELF32_R_TYPE(si->plt_rel[i].r_info);
        if (type == R_ARM_JUMP_SLOT) {
            apply_one_reloc(si, si->plt_rel[i].r_offset,
                            si->plt_rel[i].r_info, min_vaddr);
        }
    }
    host_log("[elf32] PLT relocs done");

    /* Apply Android packed relocations (APS2 format) */
    if (android_rel_addr && android_rel_sz) {
        const uint8_t *packed_src = (const uint8_t*)(android_rel_addr + base_off);
        snprintf(lb, sizeof(lb), "[elf32] applying ANDROID_REL (%u bytes packed)",
                 (unsigned)android_rel_sz);
        host_log(lb);
        /* Copy packed data to a separate buffer: apply_one_reloc writes into
           the loaded image, which overlaps the packed relocation section.
           Without this copy the decoder corrupts its own input stream. */
        uint8_t *packed_copy = (uint8_t*)malloc(android_rel_sz);
        if (!packed_copy) {
            host_log("[elf32] ANDROID_REL malloc failed");
            return -1;
        }
        memcpy(packed_copy, packed_src, android_rel_sz);
        int rc = apply_android_rel(si, packed_copy, android_rel_sz, min_vaddr, 0);
        free(packed_copy);
        if (rc != 0) {
            host_log("[elf32] ANDROID_REL failed");
            return -1;
        }
        host_log("[elf32] ANDROID_REL done");
    }

    snprintf(lb, sizeof(lb), "[elf32] init: func=%08x array=%u entries",
             (unsigned)si->init_func, (unsigned)si->init_array_count);
    host_log(lb);

    return 0;
}

/* ========================================================================
 * 64-bit ARM64 ELF loading
 * ======================================================================== */

static int load_elf64(elf_soinfo_t *si, const uint8_t *file_data, size_t file_size)
{
    const Elf64_Ehdr *ehdr = (const Elf64_Ehdr*)file_data;

    if (ehdr->e_machine != EM_AARCH64) {
        set_error("Not an AArch64 ELF (machine=%d)", ehdr->e_machine);
        return -1;
    }
    if (ehdr->e_type != ET_DYN) {
        set_error("Not a shared object (type=%d)", ehdr->e_type);
        return -1;
    }

    si->is_64bit = 1;

    /* Find load bounds */
    const Elf64_Phdr *phdr = (const Elf64_Phdr*)(file_data + ehdr->e_phoff);
    uint64_t min_vaddr = UINT64_MAX, max_vaddr = 0;

    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type != PT_LOAD) continue;
        if (phdr[i].p_vaddr < min_vaddr) min_vaddr = phdr[i].p_vaddr;
        uint64_t end = phdr[i].p_vaddr + phdr[i].p_memsz;
        if (end > max_vaddr) max_vaddr = end;
    }

    min_vaddr &= ~(uint64_t)0xFFF;
    max_vaddr = (max_vaddr + 0xFFF) & ~(uint64_t)0xFFF;
    si->size = (size_t)(max_vaddr - min_vaddr);

    si->base = (uint8_t*)VirtualAlloc(NULL, si->size,
                                       MEM_COMMIT | MEM_RESERVE,
                                       PAGE_EXECUTE_READWRITE);
    if (!si->base) {
        set_error("VirtualAlloc failed for %llu bytes", (unsigned long long)si->size);
        return -1;
    }

    memset(si->base, 0, si->size);

    /* Load segments */
    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type != PT_LOAD) continue;
        uint8_t *dest = si->base + (size_t)(phdr[i].p_vaddr - min_vaddr);
        if (phdr[i].p_filesz > 0) {
            if (phdr[i].p_offset + phdr[i].p_filesz > file_size) {
                set_error("PT_LOAD segment extends past file");
                return -1;
            }
            memcpy(dest, file_data + phdr[i].p_offset, (size_t)phdr[i].p_filesz);
        }
    }

    /* Find PT_DYNAMIC */
    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_DYNAMIC) {
            si->dynamic64 = (Elf64_Dyn*)(si->base + (size_t)(phdr[i].p_vaddr - min_vaddr));
            break;
        }
    }

    if (!si->dynamic64) {
        set_error("No PT_DYNAMIC segment");
        return -1;
    }

    /* Parse dynamic section */
    uint64_t base_off = (uint64_t)(uintptr_t)si->base - min_vaddr;
    uint64_t rela_addr = 0, relasz = 0;
    uint64_t jmprel_addr = 0, pltrelsz = 0;
    int pltrel_type = 0;
    uint64_t init_array_addr = 0, init_array_sz = 0;

    for (Elf64_Dyn *d = si->dynamic64; d->d_tag != DT_NULL; d++) {
        switch ((int)d->d_tag) {
        case DT_SYMTAB:
            si->symtab64 = (Elf64_Sym*)(uintptr_t)(d->d_un.d_ptr + base_off);
            break;
        case DT_STRTAB:
            si->strtab = (const char*)(uintptr_t)(d->d_un.d_ptr + base_off);
            break;
        case DT_STRSZ:
            si->strtab_size = (size_t)d->d_un.d_val;
            break;
        case DT_RELA:
            rela_addr = d->d_un.d_ptr;
            break;
        case DT_RELASZ:
            relasz = d->d_un.d_val;
            break;
        case DT_JMPREL:
            jmprel_addr = d->d_un.d_ptr;
            break;
        case DT_PLTRELSZ:
            pltrelsz = d->d_un.d_val;
            break;
        case DT_PLTREL:
            pltrel_type = (int)d->d_un.d_val;
            break;
        case DT_INIT:
            si->init_func64 = d->d_un.d_ptr + base_off;
            break;
        case DT_INIT_ARRAY:
            init_array_addr = d->d_un.d_ptr;
            break;
        case DT_INIT_ARRAYSZ:
            init_array_sz = d->d_un.d_val;
            break;
        }
    }

    if (rela_addr) {
        si->rela = (Elf64_Rela*)(uintptr_t)(rela_addr + base_off);
        si->rela_count = (size_t)(relasz / sizeof(Elf64_Rela));
    }
    if (jmprel_addr) {
        si->plt_rela = (Elf64_Rela*)(uintptr_t)(jmprel_addr + base_off);
        si->plt_rela_count = (size_t)(pltrelsz / sizeof(Elf64_Rela));
    }
    if (init_array_addr && init_array_sz) {
        si->init_array64 = (Elf64_Addr*)(uintptr_t)(init_array_addr + base_off);
        si->init_array64_count = (size_t)(init_array_sz / sizeof(Elf64_Addr));
    }

    /* Apply RELA relocations */
    for (size_t i = 0; i < si->rela_count; i++) {
        uint32_t type = ELF64_R_TYPE(si->rela[i].r_info);
        uint32_t sym  = (uint32_t)ELF64_R_SYM(si->rela[i].r_info);
        uint64_t *target = (uint64_t*)(si->base + (size_t)(si->rela[i].r_offset - min_vaddr));

        switch (type) {
        case R_AARCH64_RELATIVE:
            *target = (uint64_t)(uintptr_t)si->base + si->rela[i].r_addend - min_vaddr;
            break;
        case R_AARCH64_ABS64:
        case R_AARCH64_GLOB_DAT:
        case R_AARCH64_JUMP_SLOT: {
            const char *sym_name = si->strtab + si->symtab64[sym].st_name;
            void *resolved = resolve_symbol(sym_name);
            if (!resolved && ELF64_ST_BIND(si->symtab64[sym].st_info) != STB_WEAK) {
                OutputDebugStringA("ELF64: unresolved: ");
                OutputDebugStringA(sym_name);
                OutputDebugStringA("\n");
            }
            uint64_t val = resolved ? (uint64_t)(uintptr_t)resolved : 0;
            *target = val + si->rela[i].r_addend;
            break;
        }
        case R_AARCH64_NONE:
            break;
        default:
            OutputDebugStringA("ELF64: unknown reloc type\n");
            break;
        }
    }

    /* Apply PLT RELA relocations */
    for (size_t i = 0; i < si->plt_rela_count; i++) {
        uint32_t type = ELF64_R_TYPE(si->plt_rela[i].r_info);
        uint32_t sym  = (uint32_t)ELF64_R_SYM(si->plt_rela[i].r_info);
        uint64_t *target = (uint64_t*)(si->base + (size_t)(si->plt_rela[i].r_offset - min_vaddr));

        if (type == R_AARCH64_JUMP_SLOT) {
            const char *sym_name = si->strtab + si->symtab64[sym].st_name;
            void *resolved = resolve_symbol(sym_name);
            if (resolved) {
                *target = (uint64_t)(uintptr_t)resolved + si->plt_rela[i].r_addend;
            } else if (ELF64_ST_BIND(si->symtab64[sym].st_info) != STB_WEAK) {
                OutputDebugStringA("ELF64: unresolved PLT: ");
                OutputDebugStringA(sym_name);
                OutputDebugStringA("\n");
            }
        }
    }

    return 0;
}

/* ========================================================================
 * Public API
 * ======================================================================== */

elf_soinfo_t *elf_dlopen(const char *path, int flags)
{
    (void)flags;
    {
        char lb[600];
        snprintf(lb, sizeof(lb), "[elf] dlopen: %s", path);
        host_log(lb);
    }

    EnterCriticalSection(&g_loader_lock);
    g_error_buf[0] = 0;

    /* Check if already loaded */
    for (int i = 0; i < g_loaded_count; i++) {
        if (strcmp(g_loaded[i].path, path) == 0) {
            g_loaded[i].ref_count++;
            LeaveCriticalSection(&g_loader_lock);
            return &g_loaded[i];
        }
    }

    if (g_loaded_count >= MAX_LOADED) {
        set_error("Too many loaded libraries");
        LeaveCriticalSection(&g_loader_lock);
        return NULL;
    }

    host_log("[elf] opening file view");
    file_view_t fv;
    if (file_view_open(&fv, path) != 0) {
        set_error("Failed to open: %s", path);
        LeaveCriticalSection(&g_loader_lock);
        return NULL;
    }

    /* Validate ELF magic */
    if (fv.size < 16 ||
        fv.data[0] != ELFMAG0 || fv.data[1] != ELFMAG1 ||
        fv.data[2] != ELFMAG2 || fv.data[3] != ELFMAG3) {
        set_error("Not an ELF file: %s", path);
        file_view_close(&fv);
        LeaveCriticalSection(&g_loader_lock);
        return NULL;
    }

    elf_soinfo_t *si = &g_loaded[g_loaded_count];
    memset(si, 0, sizeof(*si));
    strncpy(si->path, path, MAX_PATH - 1);
    si->ref_count = 1;

    {
        char lb[128];
        snprintf(lb, sizeof(lb), "[elf] file open OK, %u bytes, class=%d, mmap=%d",
                 (unsigned)fv.size, fv.data[4], fv.is_mapped);
        host_log(lb);
    }

    int ret;
    if (fv.data[4] == ELFCLASS64) {
        ret = load_elf64(si, fv.data, fv.size);
    } else if (fv.data[4] == ELFCLASS32) {
        ret = load_elf32(si, fv.data, fv.size);
    } else {
        set_error("Unknown ELF class: %d", fv.data[4]);
        ret = -1;
    }

    /* Release the file view ASAP — segments are already copied to VirtualAlloc'd memory */
    file_view_close(&fv);
    host_log(ret == 0 ? "[elf] load_elf OK" : "[elf] load_elf FAILED");

    if (ret != 0) {
        if (si->base) VirtualFree(si->base, 0, MEM_RELEASE);
        memset(si, 0, sizeof(*si));
        LeaveCriticalSection(&g_loader_lock);
        return NULL;
    }

    g_loaded_count++;
    LeaveCriticalSection(&g_loader_lock);

    /* Call init functions */
    host_log("[elf] calling init functions");
    if (!si->is_64bit) {
        if (si->init_func) {
            typedef void (*init_fn)(void);
            host_log("[elf] calling DT_INIT");
            ((init_fn)(uintptr_t)si->init_func)();
            host_log("[elf] DT_INIT returned");
        }
        if (si->init_array) {
            char lb2[128];
            snprintf(lb2, sizeof(lb2), "[elf] calling %u init_array entries",
                     (unsigned)si->init_array_count);
            host_log(lb2);
            for (size_t i = 0; i < si->init_array_count; i++) {
                if (si->init_array[i] && si->init_array[i] != (Elf32_Addr)-1) {
                    typedef void (*init_fn)(void);
                    char lb3[128];
                    snprintf(lb3, sizeof(lb3), "[elf] init_array[%u] = %08x",
                             (unsigned)i, (unsigned)si->init_array[i]);
                    host_log(lb3);
                    ((init_fn)(uintptr_t)si->init_array[i])();
                    snprintf(lb3, sizeof(lb3), "[elf] init_array[%u] returned", (unsigned)i);
                    host_log(lb3);
                }
            }
            host_log("[elf] init_array done");
        }
    } else {
        if (si->init_func64) {
            typedef void (*init_fn)(void);
            ((init_fn)(uintptr_t)si->init_func64)();
        }
        if (si->init_array64) {
            for (size_t i = 0; i < si->init_array64_count; i++) {
                if (si->init_array64[i] && si->init_array64[i] != (Elf64_Addr)-1) {
                    typedef void (*init_fn)(void);
                    ((init_fn)(uintptr_t)si->init_array64[i])();
                }
            }
        }
    }

    return si;
}

void *elf_dlsym(elf_soinfo_t *handle, const char *symbol)
{
    if (!handle || !symbol) return NULL;

    if (!handle->is_64bit) {
        /* Walk the symbol table using SYSV hash or linear scan */
        if (!handle->symtab32 || !handle->strtab) return NULL;

        if (handle->sysv_hash) {
            uint32_t nbucket = handle->sysv_hash[0];
            uint32_t nchain  = handle->sysv_hash[1];
            uint32_t *bucket = &handle->sysv_hash[2];
            uint32_t *chain  = &handle->sysv_hash[2 + nbucket];

            /* ELF SYSV hash */
            uint32_t h = 0;
            const char *p = symbol;
            while (*p) {
                h = (h << 4) + (unsigned char)*p++;
                uint32_t g = h & 0xf0000000;
                if (g) h ^= g >> 24;
                h &= ~g;
            }

            for (uint32_t idx = bucket[h % nbucket]; idx != 0; idx = chain[idx]) {
                if (idx >= nchain) break;
                Elf32_Sym *s = &handle->symtab32[idx];
                if (s->st_shndx != SHN_UNDEF &&
                    strcmp(handle->strtab + s->st_name, symbol) == 0) {
                    return (void*)((uintptr_t)handle->base + s->st_value);
                }
            }
        }

        /* GNU hash lookup for 32-bit ELFs (most modern Android .so only have GNU hash) */
        if (handle->gnu_hash) {
            uint32_t *gh = handle->gnu_hash;
            uint32_t nbuckets   = gh[0];
            uint32_t symoffset  = gh[1];
            uint32_t bloom_size = gh[2];
            /* uint32_t bloom_shift = gh[3]; — skip bloom filter, just use buckets */
            uint32_t *bloom  = &gh[4];
            uint32_t *buckets = (uint32_t*)((uint8_t*)bloom + bloom_size * sizeof(uint32_t));
            uint32_t *chains  = &buckets[nbuckets];

            /* GNU hash function */
            uint32_t h = 5381;
            const char *p = symbol;
            while (*p) h = h * 33 + (unsigned char)*p++;

            uint32_t idx = buckets[h % nbuckets];
            if (idx >= symoffset) {
                uint32_t *chain_entry = &chains[idx - symoffset];
                for (;;) {
                    uint32_t chain_val = *chain_entry;
                    if ((chain_val | 1) == (h | 1)) {
                        Elf32_Sym *s = &handle->symtab32[idx];
                        if (s->st_shndx != SHN_UNDEF &&
                            strcmp(handle->strtab + s->st_name, symbol) == 0) {
                            return (void*)((uintptr_t)handle->base + s->st_value);
                        }
                    }
                    if (chain_val & 1) break;
                    ++chain_entry;
                    ++idx;
                }
            }
        }

        return NULL;
    } else {
        /* 64-bit symbol lookup */
        if (!handle->symtab64 || !handle->strtab) return NULL;

        /* Use SYSV hash if available (also works for 64-bit) */
        /* For now, we'll rely on callers using exported symbols which
         * are typically in the SYSV hash chain */
        uint32_t *hash = (uint32_t*)(handle->sysv_hash ? handle->sysv_hash : handle->gnu_hash);
        if (!hash) return NULL;

        uint32_t nbucket = hash[0];
        uint32_t nchain  = hash[1];
        uint32_t *bucket = &hash[2];
        uint32_t *chain  = &hash[2 + nbucket];

        uint32_t h = 0;
        const char *p = symbol;
        while (*p) {
            h = (h << 4) + (unsigned char)*p++;
            uint32_t g = h & 0xf0000000;
            if (g) h ^= g >> 24;
            h &= ~g;
        }

        for (uint32_t idx = bucket[h % nbucket]; idx != 0; idx = chain[idx]) {
            if (idx >= nchain) break;
            Elf64_Sym *s = &handle->symtab64[idx];
            if (s->st_shndx != SHN_UNDEF &&
                strcmp(handle->strtab + s->st_name, symbol) == 0) {
                return (void*)((uintptr_t)handle->base + (size_t)s->st_value);
            }
        }
        return NULL;
    }
}

int elf_dlclose(elf_soinfo_t *handle)
{
    if (!handle) return -1;

    EnterCriticalSection(&g_loader_lock);
    handle->ref_count--;
    if (handle->ref_count <= 0) {
        if (handle->base) {
            VirtualFree(handle->base, 0, MEM_RELEASE);
        }
        memset(handle, 0, sizeof(*handle));
    }
    LeaveCriticalSection(&g_loader_lock);
    return 0;
}

int elf_call_jni_onload(elf_soinfo_t *handle, void *fake_jvm)
{
    if (!handle) return -1;

    typedef int (*jni_onload_fn)(void*, void*);
    jni_onload_fn fn = (jni_onload_fn)elf_dlsym(handle, "JNI_OnLoad");
    if (!fn) {
        set_error("JNI_OnLoad not found in %s", handle->path);
        return -1;
    }

    return fn(fake_jvm, NULL);
}

void *wp_load_elf(const char *path)
{
    return (void *)elf_dlopen(path, 0);
}

void *wp_dlsym(void *handle, const char *name)
{
    return elf_dlsym((elf_soinfo_t *)handle, name);
}
