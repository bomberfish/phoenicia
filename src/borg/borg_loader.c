#include "msvc_compat.h"
/*
 * borg_loader.c — ARM/ARM64 ELF loader for Windows.
 * Loads .so files, applies relocations, resolves symbols against shim tables.
 * Target: MSVC (VS2013), ARM/ARM64.
 */
#include "borg_loader.h"
#include "arm2thumb.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <signal.h>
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
#ifndef PAGE_EXECUTE_READ
#define PAGE_EXECUTE_READ 0x20
#endif

/* These are exported by the phone's kernelbase (and present in
 * WindowsPhoneCore.lib) but the WP8.1 SDK headers hide them from the "app"
 * API partition, so declare them ourselves. */
WINBASEAPI LPVOID WINAPI VirtualAlloc(LPVOID lpAddress, SIZE_T dwSize,
                                      DWORD flAllocationType, DWORD flProtect);
WINBASEAPI BOOL WINAPI VirtualFree(LPVOID lpAddress, SIZE_T dwSize, DWORD dwFreeType);
WINBASEAPI BOOL WINAPI VirtualProtect(LPVOID lpAddress, SIZE_T dwSize,
                                      DWORD flNewProtect, PDWORD lpflOldProtect);
WINBASEAPI BOOL WINAPI FlushInstructionCache(HANDLE hProcess, LPCVOID lpBaseAddress,
                                             SIZE_T dwSize);
WINBASEAPI PVOID WINAPI AddVectoredExceptionHandler(ULONG First,
                                                    PVECTORED_EXCEPTION_HANDLER Handler);
WINBASEAPI HMODULE WINAPI GetModuleHandleW(LPCWSTR lpModuleName);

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

static void register_guest_libdl(void);
void elf_a2t_log_stats(void);
static const char *path_basename(const char *path);

/* The CRT terminates the process without a trace on an invalid parameter
 * or abort(); make both leave a line in the log first. */
static void __cdecl crt_invalid_parameter(const wchar_t *expr, const wchar_t *func,
                                          const wchar_t *file, unsigned int line,
                                          uintptr_t reserved)
{
    char lb[200];
    (void)expr; (void)file; (void)line; (void)reserved;
    snprintf(lb, sizeof(lb), "[crt] INVALID PARAMETER in %ls (tid %u) - continuing",
             func ? func : L"?", (unsigned)GetCurrentThreadId());
    host_log(lb);
}

static void __cdecl crt_abort_handler(int sig)
{
    char lb[120];
    snprintf(lb, sizeof(lb), "[crt] abort() raised signal %d on tid %u", sig,
             (unsigned)GetCurrentThreadId());
    host_log(lb);
}

void elf_loader_init(void)
{
    _set_invalid_parameter_handler(crt_invalid_parameter);
    signal(SIGABRT, crt_abort_handler);
    InitializeCriticalSectionEx(&g_loader_lock, 0, 0);
    g_sym_table_count = 0;
    g_single_sym_count = 0;
    g_error_buf[0] = 0;

    /* Loader-provided libdl symbol: the guest's libunwind needs it to find
       .ARM.exidx when a Rust panic or C++ exception unwinds. */
    elf_register_symbol("dl_unwind_find_exidx", (void*)elf_unwind_find_exidx);
    register_guest_libdl();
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
    uint8_t       *exidx;        /* PT_ARM_EXIDX (relocated), for unwinding */
    size_t         exidx_count;  /* number of 8-byte exidx entries */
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
    int            loaded_rw;    /* executable memory was refused: the image is
                                    read-write until elf_dlopen re-protects it */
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
static uint32_t g_unresolved_count = 0;

/* ------------------------------------------------------------------------
 * Memory that guest code and our own thunks run from.
 *
 * Windows Phone 8.1 gives a read-write-execute region to a plain
 * VirtualAlloc, and that is what is asked for first, always.  Windows 10
 * Mobile runs this same package and is expected to do the same: there
 * VirtualAlloc is a thin wrapper around the system call, and executable
 * private pages are known to be given to an app's JIT.  Nobody has tried
 * it with this package, though.  So when the plain call is refused, the
 * system call is made directly (ntdll), which goes past any check a newer
 * kernelbase may have put in front of it.
 *
 * VirtualAllocFromApp and VirtualProtectFromApp are no way round and are
 * not tried: the first refuses every executable protection, the second is
 * VirtualProtect behind a check for the codeGeneration capability, which
 * an 8.1 manifest cannot declare.
 *
 * What was refused, and whether the direct call got through, is logged
 * (the first few times: this is also called from the exception handler).
 * ------------------------------------------------------------------------ */
typedef LONG (WINAPI *pfn_NtAllocateVirtualMemory)(HANDLE process, PVOID *base,
                                                   ULONG_PTR zero_bits, SIZE_T *size,
                                                   ULONG type, ULONG protect);

static void *exec_alloc(SIZE_T size, const char *what)
{
    static volatile LONG s_said = 0;
    pfn_NtAllocateVirtualMemory nt = NULL;
    HMODULE ntdll;
    DWORD err;
    LONG status = 0;
    void *p;

    p = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (p) return p;                    /* always, on Windows Phone 8.1 */
    err = GetLastError();

    ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll)
        nt = (pfn_NtAllocateVirtualMemory)GetProcAddress(ntdll, "NtAllocateVirtualMemory");
    if (nt) {
        PVOID base = NULL;
        SIZE_T got = size;
        status = nt(GetCurrentProcess(), &base, 0, &got, MEM_COMMIT | MEM_RESERVE,
                    PAGE_EXECUTE_READWRITE);
        if (status >= 0) p = base;
    }
    if (InterlockedIncrement(&s_said) <= 4) {
        char lb[320];
        snprintf(lb, sizeof(lb),
                 "[borg] exec memory (%s, %u KB): VirtualAlloc(RWX) refused, err=%u%s; "
                 "NtAllocateVirtualMemory %s (status %08x) -> %p",
                 what, (unsigned)(size >> 10), (unsigned)err,
                 err == 1655 ? " (dynamic code is blocked for this process)" :
                 (err == 8 || err == 14 || err == 1455) ? " (out of memory or commit)" :
                 err == 87 ? " (the protection itself was rejected)" : "",
                 nt ? "tried" : "not found", (unsigned)status, p);
        host_log(lb);
    }
    if (!p) SetLastError(err);
    return p;
}

/* ------------------------------------------------------------------------
 * Unresolved-import trap stubs.
 *
 * An import we have no shim for used to be bound to address 0, so the first
 * call through its PLT slot was a silent jump-to-NULL crash.  Instead each
 * missing import gets a tiny Thumb thunk that loads the symbol name into r0
 * and tail-calls elf_unresolved_call(), which logs the name and returns an
 * error-ish value.  Day-1 scope is text chat, so the camera/media NDK
 * imports are expected to land here and never be called.
 * ------------------------------------------------------------------------ */

#define MAX_TRAP_STUBS 512
#define TRAP_STUB_SIZE 16

static uint8_t *g_trap_pool;
static int      g_trap_count;
static struct { const char *name; void *addr; } g_trap_index[MAX_TRAP_STUBS];

static int __cdecl elf_unresolved_call(const char *name)
{
    static int s_logged = 0;
    int ret = -1;
    /* Constructors / getters that return pointers must yield NULL, not -1. */
    if (name && (strstr(name, "_create") || strstr(name, "_new") ||
                 strstr(name, "_fromSurface") || strstr(name, "_getWindow") ||
                 strstr(name, "_getInputBuffer") || strstr(name, "_getOutputBuffer") ||
                 strstr(name, "_getOutputFormat") || strstr(name, "_forThread") ||
                 strcmp(name, "localeconv") == 0 || strcmp(name, "fgets") == 0 ||
                 strcmp(name, "fdopendir") == 0 || strcmp(name, "dladdr") == 0))
        ret = 0;
    if (s_logged < 200) {
        char lb[200];
        s_logged++;
        snprintf(lb, sizeof(lb), "[elf] CALL TO UNRESOLVED IMPORT: %s (returning %d)",
                 name ? name : "(null)", ret);
        host_log(lb);
    }
    return ret;
}

static void *get_trap_stub(const char *name)
{
    int i;
    uint8_t *st;
    uint16_t *hw;
    uint32_t *w;

    for (i = 0; i < g_trap_count; i++) {
        if (strcmp(g_trap_index[i].name, name) == 0)
            return g_trap_index[i].addr;
    }
    if (!g_trap_pool) {
        g_trap_pool = (uint8_t*)exec_alloc(MAX_TRAP_STUBS * TRAP_STUB_SIZE, "trap stubs");
        if (!g_trap_pool) return NULL;
    }
    if (g_trap_count >= MAX_TRAP_STUBS) return NULL;

    st = g_trap_pool + g_trap_count * TRAP_STUB_SIZE;
    hw = (uint16_t*)st;
    w  = (uint32_t*)st;
    hw[0] = 0x4801;   /* ldr   r0,  [pc, #4]  -> word at +8  (name)    */
    hw[1] = 0xF8DF;   /* ldr.w r12, [pc, #8]  -> word at +12 (handler) */
    hw[2] = 0xC008;
    hw[3] = 0x4760;   /* bx    r12                                      */
    w[2]  = (uint32_t)(uintptr_t)name;
    w[3]  = (uint32_t)(uintptr_t)&elf_unresolved_call;  /* Thumb bit set by MSVC */
    FlushInstructionCache(GetCurrentProcess(), st, TRAP_STUB_SIZE);

    g_trap_index[g_trap_count].name = name;
    g_trap_index[g_trap_count].addr = (void*)((uintptr_t)st | 1);
    g_trap_count++;
    return g_trap_index[g_trap_count - 1].addr;
}


static int addr_in_any_image(uintptr_t a)
{
    int i;
    for (i = 0; i < MAX_LOADED; i++) {
        if (g_loaded[i].base && a >= (uintptr_t)g_loaded[i].base &&
            a < (uintptr_t)g_loaded[i].base + g_loaded[i].size)
            return 1;
    }
    return a >= (uintptr_t)g_trap_pool && g_trap_pool &&
           a < (uintptr_t)g_trap_pool + MAX_TRAP_STUBS * TRAP_STUB_SIZE;
}

/* ========================================================================
 * Import tracing (diagnostic).  Every PLT import that resolves to a host
 * shim function is bound through a tiny thunk that can log the call.
 * Off by default; elf_trace_imports(1) turns it on (used around guest
 * calls that die without leaving any other trace).  Hot libc primitives
 * are bound directly and never traced.
 * ======================================================================== */
#if defined(_M_ARM)
#define TRACE_THUNK_SIZE 32
#define MAX_TRACE_THUNKS 1024
static uint8_t *g_trace_pool;
static int      g_trace_count;
static volatile LONG g_trace_on;

void elf_trace_imports(int on) { InterlockedExchange(&g_trace_on, on); }

static void __cdecl elf_import_trace(const char *name)
{
    char lb[160];
    if (!g_trace_on) return;
    snprintf(lb, sizeof(lb), "[imp] %u t%u %s", (unsigned)GetTickCount(),
             (unsigned)GetCurrentThreadId(), name);
    host_log(lb);
}

static int trace_is_hot(const char *n)
{
    static const char *const hot[] = {
        "malloc", "free", "calloc", "realloc", "memcpy", "memmove", "memset", "memcmp",
        "memchr", "strlen", "strcmp", "strncmp", "bcmp", "__errno", "pthread_self",
        "pthread_getspecific", "pthread_setspecific", "pthread_mutex_lock",
        "pthread_mutex_unlock", "pthread_mutex_trylock", "clock_gettime", "gettid",
        "posix_memalign", "memalign", "__memcpy_chk", "__memmove_chk", "__memset_chk",
        "__strlen_chk", "pthread_once", "pthread_key_create", "__aeabi_memcpy",
        "__aeabi_memset", "__aeabi_memclr", "__aeabi_memmove", "syscall", NULL
    };
    int i;
    for (i = 0; hot[i]; i++)
        if (strcmp(hot[i], n) == 0) return 1;
    return strncmp(n, "__aeabi_", 8) == 0 || strncmp(n, "__gnu_", 6) == 0;
}

static void *get_trace_thunk(const char *name, void *real)
{
    uint8_t *st;
    uint16_t *hw;
    uint32_t *w;

    if (!real || trace_is_hot(name)) return real;
    if (!((uintptr_t)real & 1)) return real;            /* not Thumb code: leave alone */
    if (!g_trace_pool) {
        g_trace_pool = (uint8_t*)exec_alloc(MAX_TRACE_THUNKS * TRACE_THUNK_SIZE, "trace thunks");
        if (!g_trace_pool) return real;
    }
    if (g_trace_count >= MAX_TRACE_THUNKS) return real;
    st = g_trace_pool + g_trace_count * TRACE_THUNK_SIZE;
    g_trace_count++;
    hw = (uint16_t*)st;
    w  = (uint32_t*)st;
    hw[0] = 0xB51F;                     /* push  {r0-r4, lr}        */
    hw[1] = 0x4804;                     /* ldr   r0, [pc, #16] name */
    hw[2] = 0xF8DF; hw[3] = 0xC010;     /* ldr.w ip, [pc, #16] fn   */
    hw[4] = 0x47E0;                     /* blx   ip                 */
    hw[5] = 0xE8BD; hw[6] = 0x401F;     /* pop.w {r0-r4, lr}        */
    hw[7] = 0xF8DF; hw[8] = 0xF00C;     /* ldr.w pc, [pc, #12] real */
    hw[9] = 0xBF00;
    w[5] = (uint32_t)(uintptr_t)name;
    w[6] = (uint32_t)(uintptr_t)&elf_import_trace;
    w[7] = (uint32_t)(uintptr_t)real;
    FlushInstructionCache(GetCurrentProcess(), st, TRACE_THUNK_SIZE);
    return (void*)((uintptr_t)st | 1);
}
#else
void elf_trace_imports(int on) { (void)on; }
static void *get_trace_thunk(const char *name, void *real) { (void)name; return real; }
#endif

/* Resolve the symbol a relocation refers to.
 * Order mirrors Android's linker for a plain dlopen():
 *   1. the library's own definition (st_shndx != UNDEF) — libapp.so has 42
 *      PLT slots that point at its own exported functions;
 *   2. the host shim tables (our "libc.so", "liblog.so", ...);
 *   3. exports of the other already-loaded guest libraries.
 * *is_weak is set when the reference is weak (may legally stay NULL). */
static void *resolve_reloc_symbol(elf_soinfo_t *si, uint32_t sym,
                                  const char **name_out, int *is_weak)
{
    Elf32_Sym *s = &si->symtab32[sym];
    const char *name = si->strtab + s->st_name;
    void *r;
    int i;

    if (name_out) *name_out = name;
    if (is_weak) *is_weak = (ELF32_ST_BIND(s->st_info) == STB_WEAK);

    if (sym != 0 && s->st_shndx != SHN_UNDEF)
        return (void*)((uintptr_t)si->base + s->st_value);

    r = resolve_symbol(name);
    if (r) return r;

    for (i = 0; i < MAX_LOADED; i++) {
        if (&g_loaded[i] == si || !g_loaded[i].base || g_loaded[i].is_64bit)
            continue;
        r = elf_dlsym(&g_loaded[i], name);
        if (r) return r;
    }
    return NULL;
}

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
        const char *sym_name = NULL;
        int weak = 0;
        void *resolved = resolve_reloc_symbol(si, sym, &sym_name, &weak);
        if (!resolved) {
            char lb[200];
            g_unresolved_count++;
            if (!weak) {
                /* Bind to a named trap so a call logs instead of jumping to 0 */
                resolved = get_trap_stub(sym_name);
            }
            snprintf(lb, sizeof(lb), "[elf] UNRESOLVED %s %s%s -> %s",
                     type == R_ARM_JUMP_SLOT ? "PLT" :
                     (type == R_ARM_GLOB_DAT ? "GOT" : "ABS32"),
                     sym_name, weak ? " (weak)" : "",
                     resolved ? "trap stub" : "NULL");
            host_log(lb);
        }
        if (type == R_ARM_JUMP_SLOT && resolved && sym_name &&
            si->symtab32[sym].st_shndx == SHN_UNDEF &&
            !addr_in_any_image((uintptr_t)resolved))
            resolved = get_trace_thunk(sym_name, resolved);
        if (type == R_ARM_ABS32)
            *target += (uint32_t)(uintptr_t)resolved;   /* REL: S + A */
        else
            *target = (uint32_t)(uintptr_t)resolved;
        break;
    }
    case R_ARM_REL32: {
        void *resolved = resolve_reloc_symbol(si, sym, NULL, NULL);
        if (resolved)
            *target += (uint32_t)((uintptr_t)resolved - (uintptr_t)target);
        break;
    }
    case R_ARM_NONE:
        break;
    default: {
        static int s_unk_logged = 0;
        if (s_unk_logged < 20) {
            char lb[120];
            s_unk_logged++;
            snprintf(lb, sizeof(lb), "[elf] unhandled reloc type %u at %08x",
                     (unsigned)type, (unsigned)r_offset);
            host_log(lb);
        }
        break;
    }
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
     * APS2 format (AOSP borg/linker/linker_reloc_iterators.h):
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
    si->base = (uint8_t*)exec_alloc(si->size, "image");
    if (!si->base) {
        /* No read-write-execute memory to be had (see exec_alloc; not seen
           on Windows Phone 8.1).  The image can do without: load it
           read-write, and elf_dlopen makes the text read-execute once the
           relocations are in, if the exec probe says such pages run. */
        si->base = (uint8_t*)VirtualAlloc(NULL, si->size, MEM_COMMIT | MEM_RESERVE,
                                          PAGE_READWRITE);
        if (si->base) {
            si->loaded_rw = 1;
            host_log("[borg] image loaded read-write: its text is made read-execute after relocation");
        }
    }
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

    /* Record .ARM.exidx so dl_unwind_find_exidx() can serve the guest's
       libunwind (Rust panics / C++ exceptions unwind through it). */
    for (int i = 0; i < ehdr->e_phnum; i++) {
        if (phdr[i].p_type == PT_ARM_EXIDX) {
            si->exidx = si->base + (phdr[i].p_vaddr - min_vaddr);
            si->exidx_count = phdr[i].p_memsz / 8;
            break;
        }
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

    snprintf(lb, sizeof(lb), "[elf32] symbol binding done: %u unresolved so far, %d trap stubs",
             (unsigned)g_unresolved_count, g_trap_count);
    host_log(lb);

    /* The image was written with memcpy + relocations; make sure the CPU's
       instruction cache sees it before we execute anything in it. */
    if (!FlushInstructionCache(GetCurrentProcess(), si->base, si->size)) {
        snprintf(lb, sizeof(lb), "[elf32] FlushInstructionCache failed err=%u",
                 (unsigned)GetLastError());
        host_log(lb);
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

/* ========================================================================
 * Crash diagnostics
 *
 * Guest code has no Windows unwind data (.pdata), so a fault a few frames
 * deep inside the .so can never be unwound to a host __except block — the
 * process just dies and the log goes silent.  A vectored handler runs
 * before any unwinding, so it can always record what happened.
 * ======================================================================== */

static const char *path_basename(const char *path)
{
    const char *a = strrchr(path, '\\');
    const char *b = strrchr(path, '/');
    const char *r = (a > b) ? a : b;
    return r ? r + 1 : path;
}

#ifdef _WIN32
/* "name.dll+offset" for an address in the code of a loaded Windows module;
   0 if it is not one.  (Return addresses are odd on Thumb: the caller
   passes them as they are.) */
typedef DWORD (WINAPI *pfn_GetModuleFileNameW)(HMODULE, LPWSTR, DWORD);
static int win_describe_addr(uintptr_t addr, char *buf, size_t bufsz)
{
    static pfn_GetModuleFileNameW s_name;
    static int s_looked;
    MEMORY_BASIC_INFORMATION mbi;
    WCHAR path[260];
    char name[80];
    const WCHAR *base;
    DWORD n = 0, i;
    if (!VirtualQuery((void *)(addr & ~(uintptr_t)1), &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT || mbi.Type != 0x1000000 /* MEM_IMAGE */) return 0;
    /* any of the four executable protections (two of their names are not
       in the phone's headers): 0x10, 0x20, 0x40, 0x80 */
    if (!(mbi.Protect & 0xF0))
        return 0;
    if (!s_looked) {
        HMODULE k = GetModuleHandleW(L"kernelbase.dll");
        s_looked = 1;
        if (k) s_name = (pfn_GetModuleFileNameW)GetProcAddress(k, "GetModuleFileNameW");
    }
    if (s_name) n = s_name((HMODULE)mbi.AllocationBase, path, 259);
    path[n < 259 ? n : 259] = 0;
    base = path;
    for (i = 0; i < n; i++)
        if (path[i] == L'\\' || path[i] == L'/') base = path + i + 1;
    for (i = 0; base[i] && i < sizeof(name) - 1; i++)
        name[i] = base[i] < 128 ? (char)base[i] : '?';
    name[i] = 0;
    snprintf(buf, bufsz, "%s+0x%x", name[0] ? name : "(module)",
             (unsigned)(addr - (uintptr_t)mbi.AllocationBase));
    return 1;
}
#endif

int elf_describe_addr(uintptr_t addr, char *buf, size_t bufsz)
{
    int i;
    for (i = 0; i < MAX_LOADED; i++) {
        elf_soinfo_t *l = &g_loaded[i];
        if (l->base && addr >= (uintptr_t)l->base &&
            addr < (uintptr_t)l->base + l->size) {
            snprintf(buf, bufsz, "%s+0x%x", path_basename(l->path),
                     (unsigned)(addr - (uintptr_t)l->base));
            return 1;
        }
    }
    if (g_trap_pool && addr >= (uintptr_t)g_trap_pool &&
        addr < (uintptr_t)g_trap_pool + MAX_TRAP_STUBS * TRAP_STUB_SIZE) {
        snprintf(buf, bufsz, "trap-stub+0x%x",
                 (unsigned)(addr - (uintptr_t)g_trap_pool));
        return 1;
    }
#if defined(_M_ARM)
    {
        extern uint32_t elf_a2t_origin(uint32_t addr);
        uint32_t o = elf_a2t_origin((uint32_t)addr);
        if (o) {
            char d[96];
            elf_describe_addr(o, d, sizeof(d));
            snprintf(buf, bufsz, "a2t copy of %s", d);
            return 1;
        }
    }
#endif
    snprintf(buf, bufsz, "%08x", (unsigned)addr);
    return 0;
}

void *elf_unwind_find_exidx(void *pc, int *pcount)
{
    uintptr_t a = (uintptr_t)pc;
    int i;
    for (i = 0; i < MAX_LOADED; i++) {
        elf_soinfo_t *l = &g_loaded[i];
        if (l->base && !l->is_64bit && a >= (uintptr_t)l->base &&
            a < (uintptr_t)l->base + l->size) {
            if (pcount) *pcount = (int)l->exidx_count;
            return l->exidx;
        }
    }
    if (pcount) *pcount = 0;
    return NULL;
}


/* ========================================================================
 * ARM-state recovery.
 *
 * WP8.1 only supports Thumb-2.  Guest ARM (A32) code does execute, but the
 * first interrupt or page fault taken in ARM state is delivered to us as
 * STATUS_ILLEGAL_INSTRUCTION with a precise context (measured on a Lumia
 * 1020: an ARM-state loop dies within ~0.2-0.7 ms), and the kernel cannot
 * resume ARM state (it forces the T bit).  So the vectored handler below
 * translates the single interrupted ARM instruction into Thumb-2
 * (arm2thumb.c), resumes in that copy, and the copy jumps straight back to
 * the original ARM code at the next instruction.  ARM code therefore runs
 * natively and pays one exception (~15 us) per interrupt it absorbs.
 * ======================================================================== */
#if defined(_M_ARM)
#define A2T_CHUNK_SIZE (256 * 1024)

static CRITICAL_SECTION g_a2t_lock;
static volatile LONG    g_a2t_lock_state = 0;   /* 0 none, 1 initialising, 2 ready */
static uint8_t  *g_a2t_chunk;
static uint32_t  g_a2t_chunk_used;
static uint32_t *g_a2t_keys;                    /* open-addressing hash: ARM pc -> snippet */
static uint32_t *g_a2t_vals;
static uint32_t  g_a2t_cap, g_a2t_count;
static volatile LONG g_a2t_redirects, g_a2t_unsupported;

static void a2t_lock(void)
{
    if (g_a2t_lock_state != 2) {
        if (InterlockedCompareExchange(&g_a2t_lock_state, 1, 0) == 0) {
            InitializeCriticalSectionEx(&g_a2t_lock, 0, 0);
            InterlockedExchange(&g_a2t_lock_state, 2);
        } else {
            while (g_a2t_lock_state != 2) { /* spin: another thread is initialising */ }
        }
    }
    EnterCriticalSection(&g_a2t_lock);
}

static int a2t_grow(void)
{
    uint32_t ncap = g_a2t_cap ? g_a2t_cap * 2 : 8192, i;
    uint32_t *nk = (uint32_t*)VirtualAlloc(NULL, ncap * 8, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    uint32_t *nv;
    if (!nk) return 0;
    nv = nk + ncap;
    for (i = 0; i < g_a2t_cap; i++) {
        if (g_a2t_keys[i]) {
            uint32_t h = (g_a2t_keys[i] >> 2) * 2654435761u & (ncap - 1);
            while (nk[h]) h = (h + 1) & (ncap - 1);
            nk[h] = g_a2t_keys[i];
            nv[h] = g_a2t_vals[i];
        }
    }
    if (g_a2t_keys) VirtualFree(g_a2t_keys, 0, MEM_RELEASE);
    g_a2t_keys = nk; g_a2t_vals = nv; g_a2t_cap = ncap;
    return 1;
}

/* Returns the address of the Thumb-2 copy of the ARM instruction at pc
 * (0 on failure).  *flags receives the A2T_* flags. */
static uint32_t a2t_snippet_for(uint32_t pc, int *flags)
{
    uint32_t h, res = 0;
    int fl = 0, n;

    a2t_lock();
    if (g_a2t_count * 2 >= g_a2t_cap && !a2t_grow()) goto out;
    h = (pc >> 2) * 2654435761u & (g_a2t_cap - 1);
    while (g_a2t_keys[h]) {
        if (g_a2t_keys[h] == pc) {
            res = g_a2t_vals[h] & ~3u;
            fl = (int)(g_a2t_vals[h] & 3);
            goto out;
        }
        h = (h + 1) & (g_a2t_cap - 1);
    }
    if (!g_a2t_chunk || g_a2t_chunk_used + A2T_MAX_BYTES > A2T_CHUNK_SIZE) {
        g_a2t_chunk = (uint8_t*)exec_alloc(A2T_CHUNK_SIZE, "ARM-state snippets");
        g_a2t_chunk_used = 0;
        if (!g_a2t_chunk) goto out;
    }
    res = (uint32_t)(uintptr_t)(g_a2t_chunk + g_a2t_chunk_used);
    n = a2t_translate_insn(pc, *(const uint32_t*)(uintptr_t)pc, res, (uint8_t*)(uintptr_t)res, &fl);
    FlushInstructionCache(GetCurrentProcess(), (void*)(uintptr_t)res, n);
    g_a2t_chunk_used += (uint32_t)n;
    g_a2t_keys[h] = pc;
    g_a2t_vals[h] = res | (uint32_t)(fl & 3);    /* snippets are 4-aligned */
    g_a2t_count++;
out:
    LeaveCriticalSection(&g_a2t_lock);
    if (flags) *flags = fl;
    return res;
}

/* Diagnostic: which ARM instruction does a snippet address belong to? */
static uint32_t a2t_snippet_origin(uint32_t addr)
{
    uint32_t i, best = 0, bestv = 0;
    if (!g_a2t_keys) return 0;
    for (i = 0; i < g_a2t_cap; i++) {
        uint32_t v = g_a2t_vals[i] & ~3u;
        if (g_a2t_keys[i] && v <= addr && addr < v + A2T_MAX_BYTES && v >= bestv) {
            bestv = v; best = g_a2t_keys[i];
        }
    }
    return best;
}

static int addr_in_guest_image(uint32_t a);

/* Called first thing from the vectored handler.  Returns 1 if the context
 * was redirected and execution should continue. */
static int a2t_try_recover(EXCEPTION_RECORD *er, CONTEXT *c)
{
    static volatile LONG s_logged = 0;
    static uint32_t s_last_unsup_pc = 0;
    static int s_unsup_repeat = 0;
    uint32_t pc, w, snip;
    int fl = 0;

    if (c->Cpsr & 0x20) return 0;                       /* Thumb state: not ours */
    if (er->ExceptionCode != 0xC000001D) return 0;      /* real faults keep their code */
    pc = (uint32_t)c->Pc & ~3u;
    if (!addr_in_guest_image(pc)) return 0;
    w = *(const uint32_t*)(uintptr_t)pc;
    if ((w & 0x0FF000F0) == 0x07F000F0) return 0;       /* a genuine UDF (abort/trap) */

    snip = a2t_snippet_for(pc, &fl);
    if (!snip) return 0;
    if (fl & A2T_UNSUPPORTED) {
        /* The copy just re-enters ARM state at the same instruction, which
           works for interrupts but would loop forever on a page fault. */
        InterlockedIncrement(&g_a2t_unsupported);
        if (s_last_unsup_pc == pc) {
            if (++s_unsup_repeat > 64) return 0;
        } else {
            s_last_unsup_pc = pc; s_unsup_repeat = 0;
        }
    }
    InterlockedIncrement(&g_a2t_redirects);
    if (s_logged < 8 || (fl & A2T_UNSUPPORTED && s_logged < 40)) {
        char lb[200], d[96];
        InterlockedIncrement(&s_logged);
        elf_describe_addr(pc, d, sizeof(d));
        snprintf(lb, sizeof(lb), "[a2t] ARM-state interrupt at %s (insn %08x)%s -> Thumb copy %08x",
                 d, (unsigned)w, (fl & A2T_UNSUPPORTED) ? " UNSUPPORTED" : "", (unsigned)snip);
        host_log(lb);
    }
    c->Pc = snip | 1;
    c->Cpsr = (c->Cpsr | 0x20) & ~0x0600FC00u;          /* Thumb, no IT state */
    return 1;
}

uint32_t elf_a2t_origin(uint32_t addr) { return a2t_snippet_origin(addr & ~1u); }

void elf_a2t_log_stats(void)
{
    char lb[160];
    snprintf(lb, sizeof(lb), "[a2t] stats: %d ARM-state recoveries, %u distinct instructions, %d unsupported hits",
             (int)g_a2t_redirects, (unsigned)g_a2t_count, (int)g_a2t_unsupported);
    host_log(lb);
}
#else
void elf_a2t_log_stats(void) {}
#endif

static volatile LONG g_veh_reports = 0;
#if defined(_M_ARM)
static volatile LONG g_arm_probe_active;
#endif
static const char *g_diag_stage = "idle";

#if defined(_M_ARM)
static int addr_in_guest_image(uint32_t a)
{
    int i;
    for (i = 0; i < MAX_LOADED; i++) {
        elf_soinfo_t *l = &g_loaded[i];
        if (l->base && !l->is_64bit && a >= (uint32_t)(uintptr_t)l->base &&
            a < (uint32_t)(uintptr_t)l->base + l->size)
            return 1;
    }
    return 0;
}
#endif

/* ========================================================================
 * Read-ack probes (diagnostic).
 *
 * Discord marks a channel read when its chat list rests at the end.  Here
 * the guest is told so and never sends the ack, and which of its own checks
 * says no cannot be read off the binary.  A probe is an undefined Thumb
 * instruction written over the first half of an instruction of libapp.so:
 * the handler notes the registers, puts the instruction back, and puts an
 * undefined instruction on the one after, which restores the probe when it
 * is reached.  The sites are those of build 359201 (see
 * notes/leyline-read-ack-gate.md); the bytes there are checked first and
 * nothing is written if one differs.
 * ======================================================================== */
#if defined(_M_ARM)
#define PHOENICIA_READ_PROBES 1
#endif

#if defined(PHOENICIA_READ_PROBES)
#define RP_UDF 0xDE5Au          /* not one of the codes Windows gives a meaning */

enum {
    RP_RANGE, RP_RANGE_RET, RP_CHAT_CB,
    RP_TRY, RP_BUSY, RP_STATE, RP_GATE, RP_MODE0, RP_ACK, RP_EXIT,
    RP_CHECK, RP_F_IN, RP_F_ENTRY, RP_F_E796, RP_F_TOUNREAD, RP_F_HASUNREAD,
    RP_F_VALUE, RP_F_LAST, RP_F_EARLY1, RP_F_RET,
    RP_ACT_OK, RP_ACT_STATE, RP_ACT_RES,
    RP_COUNT
};

typedef struct {
    uint32_t va, next;          /* the probed instruction and the one after */
    uint8_t  b0, b1;            /* the first two bytes expected at va */
    uint16_t orig, next_orig;
} rp_site_t;

static rp_site_t s_rp[RP_COUNT] = {
    /* RP_RANGE        */ { 0x00782652, 0x00782656, 0x81, 0xea },
    /* RP_RANGE_RET    */ { 0x007A11C0, 0x007A11C4, 0x5f, 0xfa },
    /* RP_CHAT_CB      */ { 0x0246E04A, 0x0246E04C, 0x04, 0x46 },
    /* RP_TRY          */ { 0x02443FF8, 0x02443FFC, 0x2d, 0xe9 },
    /* RP_BUSY         */ { 0x02444086, 0x02444088, 0x00, 0x28 },
    /* RP_STATE        */ { 0x02444090, 0x02444094, 0x80, 0xf0 },
    /* RP_GATE         */ { 0x0244445A, 0x0244445E, 0x8a, 0xf8 },
    /* RP_MODE0        */ { 0x0244417E, 0x02444182, 0x94, 0xf8 },
    /* RP_ACK          */ { 0x02444174, 0x02444178, 0xcd, 0xf8 },
    /* RP_EXIT         */ { 0x02444192, 0x02444194, 0x20, 0x46 },
    /* RP_CHECK        */ { 0x017AF5D2, 0x017AF5D4, 0x83, 0xb0 },
    /* RP_F_IN         */ { 0x0206FE46, 0x0206FE48, 0x04, 0x46 },
    /* RP_F_ENTRY      */ { 0x0206FE66, 0x0206FE68, 0x00, 0x28 },
    /* RP_F_E796       */ { 0x0206FF10, 0x0206FF12, 0x00, 0x28 },
    /* RP_F_TOUNREAD   */ { 0x0206FF4E, 0x0206FF50, 0x20, 0x46 },
    /* RP_F_HASUNREAD  */ { 0x0206FF5A, 0x0206FF5E, 0x47, 0xf2 },
    /* RP_F_VALUE      */ { 0x0206FF6A, 0x0206FF6C, 0x07, 0x46 },
    /* RP_F_LAST       */ { 0x0206FF98, 0x0206FF9C, 0x08, 0xf1 },
    /* RP_F_EARLY1     */ { 0x0206FFC8, 0x0206FFCA, 0x01, 0x27 },
    /* RP_F_RET        */ { 0x0206FFC0, 0x0206FFC2, 0x38, 0x46 },
    /* RP_ACT_OK       */ { 0x019E509C, 0x019E509E, 0x04, 0x98 },
    /* RP_ACT_STATE    */ { 0x0328B912, 0x0328B916, 0x9d, 0xf8 },
    /* RP_ACT_RES      */ { 0x019E50BC, 0x019E50BE, 0x04, 0x46 },
};

static uint32_t s_rp_base;              /* where libapp.so is, once armed */
static volatile LONG s_rp_lock;
static char s_rp_trace[1500];           /* one attempt to ack, entry to exit */
static int  s_rp_open, s_rp_len;
static unsigned s_rp_seq, s_rp_emitted, s_rp_same, s_rp_force;
static uint32_t s_rp_seen[6];           /* hashes of the last traces written */
static char s_rp_last_cb[200], s_rp_last_range[200];
static unsigned s_rp_cb_lines, s_rp_range_lines, s_rp_drop_lines;

static int rp_rd(uint32_t a, void *out, unsigned n)
{
    MEMORY_BASIC_INFORMATION m;
    if (a < 0x10000 || !VirtualQuery((void*)(uintptr_t)a, &m, sizeof(m))) return 0;
    if (m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    if ((uintptr_t)a + n > (uintptr_t)m.BaseAddress + m.RegionSize) return 0;
    memcpy(out, (void*)(uintptr_t)a, n);
    return 1;
}
static uint32_t rp_u32(uint32_t a) { uint32_t v = 0xBAD0BAD0u; rp_rd(a, &v, 4); return v; }
static unsigned rp_u16(uint32_t a) { uint16_t v = 0xBAD0; rp_rd(a, &v, 2); return v; }
static unsigned rp_u8(uint32_t a)  { uint8_t v = 0xEE; rp_rd(a, &v, 1); return v; }

static void rp_poke(uint32_t va, uint16_t v)
{
    uint16_t *p = (uint16_t*)(uintptr_t)(s_rp_base + va);
    *p = v;
    FlushInstructionCache(GetCurrentProcess(), p, 2);
}

static void rp_add(const char *fmt, ...)
{
    va_list ap;
    int n;
    if (!s_rp_open || s_rp_len > (int)sizeof(s_rp_trace) - 200) return;
    va_start(ap, fmt);
    n = _vsnprintf(s_rp_trace + s_rp_len, sizeof(s_rp_trace) - 1 - s_rp_len, fmt, ap);
    va_end(ap);
    if (n > 0) s_rp_len += n;
    s_rp_trace[s_rp_len] = 0;
}

/* Write the attempt, unless one just like it was written a moment ago: the
   guest tries on every range, and only a change says anything. */
static void rp_emit(void)
{
    char lb[400];
    uint32_t h = 2166136261u;
    int i, off;
    s_rp_open = 0;
    for (i = 0; i < s_rp_len; i++) h = (h ^ (uint8_t)s_rp_trace[i]) * 16777619u;
    if (!s_rp_force) {
        for (i = 0; i < 6; i++)
            if (s_rp_seen[i] == h) { s_rp_same++; return; }
    } else {
        s_rp_force--;
    }
    if (s_rp_emitted >= 700) return;
    s_rp_seen[s_rp_emitted++ % 6] = h;
    for (off = 0; off < s_rp_len; off += 330) {
        _snprintf(lb, sizeof(lb), "[rp] try #%u%s (%u like earlier ones not shown)%s %.330s",
                  s_rp_seq, off ? " cont." : "", s_rp_same, off ? "" : ":", s_rp_trace + off);
        lb[sizeof(lb) - 1] = 0;
        host_log(lb);
    }
    s_rp_same = 0;
}

static void rp_note(int id, CONTEXT *c)
{
    uint32_t base = s_rp_base;
    char lb[400];

    switch (id) {
    case RP_RANGE: {
        /* on_range, at the epoch compare */
        unsigned at_end = rp_u8(c->Sp + 0x34);
        int differs = c->R0 != c->R11 || c->R1 != c->R10;
        if (c->R8 != 0 && !differs) break;      /* still scrolling: of no interest */
        _snprintf(lb, sizeof(lb), "[rp] range list=%08x start=%d end=%d scrolling=%u atEnd=%u epoch list=%x:%x event=%x:%x%s",
                  (unsigned)c->R4 - 0x10, (int)c->R5, (int)c->R6, (unsigned)c->R8, at_end,
                  (unsigned)c->R1, (unsigned)c->R0, (unsigned)c->R10, (unsigned)c->R11,
                  differs ? " EPOCH DIFFERS" : "");
        lb[sizeof(lb) - 1] = 0;
        if (strcmp(lb, s_rp_last_range) != 0 && s_rp_range_lines < 500) {
            s_rp_range_lines++;
            strcpy(s_rp_last_range, lb);
            host_log(lb);
            if (at_end == 1) s_rp_force = 3;    /* show what the guest does with it */
        }
        break;
    }
    case RP_RANGE_RET:
        if ((c->R0 & 0xFF) == 2 && s_rp_drop_lines < 60) {
            s_rp_drop_lines++;
            _snprintf(lb, sizeof(lb), "[rp] range DROPPED by the list %08x", (unsigned)c->R7);
            host_log(lb);
        }
        break;
    case RP_CHAT_CB: {
        /* the chat's range callback: R0 the chat, R1 its second argument */
        uint32_t list = rp_u32(c->R0 + 0x3F14);
        unsigned pend = rp_u32(list + 0x288), at_end = rp_u8(list + 0x3FA);
        int calls = rp_u32(list + 8) < 0x7FFFFFFFu &&
                    (pend != 0xFFFFFFFFu ? c->R1 != 0 : at_end == 1 || (at_end == 2 && c->R1 != 0));
        _snprintf(lb, sizeof(lb), "[rp] chat range callback: chat=%08x list=%08x arg=%u list+8=%x pending-scroll=%x atEnd=%u -> %s",
                  (unsigned)c->R0, (unsigned)list, (unsigned)c->R1, (unsigned)rp_u32(list + 8),
                  pend, at_end, calls ? "tries to ack" : "does not try");
        lb[sizeof(lb) - 1] = 0;
        if (strcmp(lb, s_rp_last_cb) != 0 && s_rp_cb_lines < 400) {
            s_rp_cb_lines++;
            strcpy(s_rp_last_cb, lb);
            host_log(lb);
        }
        break;
    }
    case RP_TRY: {
        uint32_t self = c->R0, lr = (c->Lr & ~1u) - base;
        if (s_rp_open) { rp_add(" | NO EXIT SEEN"); rp_emit(); }
        s_rp_open = 1;
        s_rp_len = 0;
        s_rp_seq++;
        rp_add("chat=%08x from=%s%x mode=%u state=%x:%x load=%u e0=%u last-caught=%u hold602=%u chat-atEnd=%u chan=..%06u",
               (unsigned)self, lr == 0x246E0A0 ? "range+" : "+", (unsigned)lr, rp_u8(c->Sp + 8),
               (unsigned)rp_u32(self + 0x1C04), (unsigned)rp_u32(self + 0x1C00),
               rp_u8(self + 0x401A), rp_u8(self + 0x30E0), rp_u8(self + 0x4014),
               rp_u8(self + 0x602), rp_u8(self + 0x4013), (unsigned)(rp_u32(self + 0x3630) % 1000000u));
        break;
    }
    case RP_BUSY:
        rp_add(" | busy=%u", (unsigned)c->R0);
        break;
    case RP_STATE:
        rp_add(" state=%x:%x", (unsigned)c->R1, (unsigned)c->R0);
        break;
    case RP_GATE: {
        uint32_t ret = (rp_u32(c->Sp + 0x7C) & ~1u) - base;
        uint32_t list = rp_u32(c->R9 + 0xE34);
        rp_add(" | gate(from +%x%s): caught-up=%u at-bottom=%u loaded=%u; list=%08x pending-scroll=%x atEnd=%u own-at-end=%u f2=%u rows=%u load=%u e0=%u",
               (unsigned)ret, ret == 0x24440C8 ? ", the ack's" : "",
               (unsigned)(c->R0 & 0xFF), (unsigned)(c->R1 & 0xFF), (unsigned)(c->R6 & 0xFF),
               (unsigned)list, (unsigned)rp_u32(list + 0x288), rp_u8(list + 0x3FA),
               rp_u8(list + 0x3ED), rp_u8(list + 0x3F2), (unsigned)rp_u32(list + 0x3C8),
               rp_u8(c->R9 + 0x401A - 0x30E0), rp_u8(c->R9));
        break;
    }
    case RP_MODE0:
        rp_add(" | mode 0: hold602=%u", rp_u8(c->R4 + 0x602));
        break;
    case RP_ACK:
        rp_add(" | ACK CALLED");
        break;
    case RP_EXIT:
        if (s_rp_open) { rp_add(" | exit=%u", (unsigned)c->R6); rp_emit(); }
        break;
    case RP_CHECK: {
        uint32_t a5 = c->R2;
        rp_add(" | check(from +%x): flags=%u,%u,%u,%u,%u,%u",
               (unsigned)((c->Lr & ~1u) - base), rp_u8(a5), rp_u8(a5 + 1), rp_u8(a5 + 2),
               rp_u8(a5 + 3), rp_u8(a5 + 4), rp_u8(a5 + 5));
        break;
    }
    case RP_F_IN:
        rp_add(" | unread-check: queue=%x:%x table=%u",
               (unsigned)rp_u32(c->R0 + 0x3B5C), (unsigned)rp_u32(c->R0 + 0x3B58),
               (unsigned)rp_u32(c->R0 + 0x714C));
        break;
    case RP_F_ENTRY:
        rp_add(" channel-known=%u", c->R0 != 0);
        break;
    case RP_F_E796:
        rp_add(" e796=%u type=%u", (unsigned)c->R0, rp_u16(c->R10 + 0x98));
        break;
    case RP_F_TOUNREAD:  rp_add(" asks-has-unread"); break;
    case RP_F_HASUNREAD: rp_add(" has-unread"); break;
    case RP_F_VALUE:     rp_add(" value=%u", (unsigned)c->R0); break;
    case RP_F_LAST:      rp_add(" last-checks"); break;
    case RP_F_EARLY1:    rp_add(" early-yes"); break;
    case RP_F_RET:       rp_add(" -> %u", (unsigned)c->R7); break;
    /* the "is the app active" question the gate asks its services */
    case RP_ACT_OK:
        rp_add(" | active?: app-reachable=%u", (unsigned)(rp_u32(c->Sp + 0x10) & 1));
        break;
    case RP_ACT_STATE:
        rp_add(" app-state=%x:%x flag20=%u flag21=%u", (unsigned)rp_u32(c->Sp + 4),
               (unsigned)rp_u32(c->Sp), rp_u8(c->Sp + 0x20), rp_u8(c->Sp + 0x21));
        break;
    case RP_ACT_RES:
        rp_add(" answer=%u (0 is active)", (unsigned)(c->R0 & 0xFF));
        break;
    }
}

/* An exception at a probe, or at the instruction after one: 1 if it was
   ours and the thread can go on where it was. */
static int rp_hit(CONTEXT *c)
{
    uint32_t va;
    int i, ours = 0;

    if (!s_rp_base || !(c->Cpsr & 0x20)) return 0;
    va = (c->Pc & ~1u) - s_rp_base;
    if (va < 0x00700000u || va > 0x03300000u) return 0;

    while (InterlockedExchange(&s_rp_lock, 1)) Sleep(0);
    for (i = 0; i < RP_COUNT; i++) {
        rp_site_t *s = &s_rp[i];
        if (va == s->va) {
            ours = 1;
            /* another thread may have put the instruction back already */
            if (*(uint16_t*)(uintptr_t)(s_rp_base + va) == RP_UDF) {
                rp_note(i, c);
                rp_poke(s->va, s->orig);
                rp_poke(s->next, RP_UDF);
            }
            break;
        }
        if (va == s->next) {
            ours = 1;
            if (*(uint16_t*)(uintptr_t)(s_rp_base + va) == RP_UDF) {
                rp_poke(s->next, s->next_orig);
                rp_poke(s->va, RP_UDF);
            }
            break;
        }
    }
    InterlockedExchange(&s_rp_lock, 0);
    return ours;
}

static void rp_arm(elf_soinfo_t *si)
{
    uint32_t base = (uint32_t)(uintptr_t)si->base;
    MEMORY_BASIC_INFORMATION mbi;
    char lb[200];
    int i;

    if (si->is_64bit || _stricmp(path_basename(si->path), "libapp.so") != 0) return;
    if (si->size < 0x03300000u) return;
    if (!VirtualQuery(si->base, &mbi, sizeof(mbi)) || mbi.Protect != PAGE_EXECUTE_READWRITE) {
        host_log("[rp] the image is not writable: no read-ack probes");
        return;
    }
    for (i = 0; i < RP_COUNT; i++) {
        const uint8_t *p = (const uint8_t*)(uintptr_t)(base + s_rp[i].va);
        if (p[0] != s_rp[i].b0 || p[1] != s_rp[i].b1) {
            snprintf(lb, sizeof(lb), "[rp] site %d at +%x holds %02x %02x, not %02x %02x: another build, no read-ack probes",
                     i, (unsigned)s_rp[i].va, p[0], p[1], s_rp[i].b0, s_rp[i].b1);
            host_log(lb);
            return;
        }
    }
    s_rp_base = base;
    for (i = 0; i < RP_COUNT; i++) {
        s_rp[i].orig = *(const uint16_t*)(uintptr_t)(base + s_rp[i].va);
        s_rp[i].next_orig = *(const uint16_t*)(uintptr_t)(base + s_rp[i].next);
        rp_poke(s_rp[i].va, RP_UDF);
    }
    snprintf(lb, sizeof(lb), "[rp] %d read-ack probes set in libapp.so at %08x", RP_COUNT, (unsigned)base);
    host_log(lb);
}
#endif /* PHOENICIA_READ_PROBES */

#if defined(_M_ARM)
static LONG CALLBACK elf_vectored_handler(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    CONTEXT *c = ep->ContextRecord;
    DWORD code = er->ExceptionCode;
    char lb[400], d1[96], d2[96];
    uint32_t *sp;
    int i, found;
    MEMORY_BASIC_INFORMATION mbi;

#if defined(PHOENICIA_READ_PROBES)
    if (code == 0xC000001D && rp_hit(c))
        return EXCEPTION_CONTINUE_EXECUTION;
#endif

    /* An interrupt or page fault taken while guest code was in ARM state:
       continue in a Thumb-2 copy of the interrupted instruction. */
    if (code == 0xC000001D && !(c->Cpsr & 0x20) && !g_arm_probe_active &&
        a2t_try_recover(er, c))
        return EXCEPTION_CONTINUE_EXECUTION;

    /* Leave a one-line trace of every other exception (C++ throws, WinRT
       failures, fail-fast codes) so that a silent process death still
       shows its last exception in the log. */
    {
        static volatile LONG s_any = 0;
        if (code != 0x406D1388 && s_any < 40) {
            InterlockedIncrement(&s_any);
            elf_describe_addr((uintptr_t)c->Pc, d1, sizeof(d1));
            snprintf(lb, sizeof(lb), "[exc] code=%08x tid=%u pc=%08x (%s) lr=%08x flags=%x np=%u i0=%08x i1=%08x",
                     (unsigned)code, (unsigned)GetCurrentThreadId(), (unsigned)c->Pc, d1,
                     (unsigned)c->Lr, (unsigned)er->ExceptionFlags, (unsigned)er->NumberParameters,
                     er->NumberParameters > 0 ? (unsigned)er->ExceptionInformation[0] : 0,
                     er->NumberParameters > 1 ? (unsigned)er->ExceptionInformation[1] : 0);
            host_log(lb);
        }
    }

    /* Ignore C++ / WinRT exceptions and debugger chatter; we only care
       about hardware-style faults. */
    if (code == 0xE06D7363 || code == 0x406D1388 || code == 0x40010006 ||
        code == 0x4001000A || code == 0x40080201 || code == 0x80000003)
        return EXCEPTION_CONTINUE_SEARCH;
    if ((code & 0xF0000000) != 0xC0000000 && (code & 0xF0000000) != 0x80000000)
        return EXCEPTION_CONTINUE_SEARCH;
    if (g_arm_probe_active) return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&g_veh_reports) > 6)
        return EXCEPTION_CONTINUE_SEARCH;

    snprintf(lb, sizeof(lb), "[crash] ===== exception %08x during '%s' (tid %u) =====",
             (unsigned)code, g_diag_stage, (unsigned)GetCurrentThreadId());
    host_log(lb);

    elf_describe_addr((uintptr_t)c->Pc, d1, sizeof(d1));
    elf_describe_addr((uintptr_t)c->Lr, d2, sizeof(d2));
    snprintf(lb, sizeof(lb), "[crash] pc=%08x (%s)  lr=%08x (%s)  sp=%08x  cpsr=%08x (%s mode)",
             (unsigned)c->Pc, d1, (unsigned)c->Lr, d2, (unsigned)c->Sp,
             (unsigned)c->Cpsr, (c->Cpsr & 0x20) ? "Thumb" : "ARM");
    host_log(lb);

    if (code == 0xC0000005 && er->NumberParameters >= 2) {
        ULONG_PTR kind = er->ExceptionInformation[0];
        elf_describe_addr((uintptr_t)er->ExceptionInformation[1], d1, sizeof(d1));
        snprintf(lb, sizeof(lb), "[crash] access violation: %s address %08x (%s)",
                 kind == 0 ? "READ of" : (kind == 1 ? "WRITE to" :
                 (kind == 8 ? "EXECUTE at" : "?")),
                 (unsigned)er->ExceptionInformation[1], d1);
        host_log(lb);
    }

    snprintf(lb, sizeof(lb), "[crash] r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x",
             (unsigned)c->R0, (unsigned)c->R1, (unsigned)c->R2, (unsigned)c->R3,
             (unsigned)c->R4, (unsigned)c->R5, (unsigned)c->R6);
    host_log(lb);
    snprintf(lb, sizeof(lb), "[crash] r7=%08x r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x",
             (unsigned)c->R7, (unsigned)c->R8, (unsigned)c->R9, (unsigned)c->R10,
             (unsigned)c->R11, (unsigned)c->R12);
    host_log(lb);

    /* Protection of the page we were executing */
    if (VirtualQuery((void*)(uintptr_t)c->Pc, &mbi, sizeof(mbi))) {
        snprintf(lb, sizeof(lb), "[crash] pc page: state=%x protect=%x type=%x",
                 (unsigned)mbi.State, (unsigned)mbi.Protect, (unsigned)mbi.Type);
        host_log(lb);
    }

    /* A fault outside the guest is in a Windows module: the app's own exe
       or a system DLL (the XAML framework, say).  Which one, and how far
       into it, is what tells them apart afterwards. */
    if (win_describe_addr((uintptr_t)c->Pc, d1, sizeof(d1))) {
        snprintf(lb, sizeof(lb), "[crash] pc is in %s", d1);
        host_log(lb);
    }
    if (win_describe_addr((uintptr_t)c->Lr, d1, sizeof(d1))) {
        snprintf(lb, sizeof(lb), "[crash] lr is in %s", d1);
        host_log(lb);
    }

    /* Poor man's backtrace: stack words that point into guest code, or
       into the code of a Windows module. */
    sp = (uint32_t*)(uintptr_t)(c->Sp & ~3u);
    found = 0;
    if (VirtualQuery(sp, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
        uint32_t *end = (uint32_t*)((uint8_t*)mbi.BaseAddress + mbi.RegionSize);
        for (i = 0; i < 1024 && sp + i < end && found < 40; i++) {
            if (elf_describe_addr((uintptr_t)sp[i], d1, sizeof(d1)) ||
                ((sp[i] & 1) && win_describe_addr((uintptr_t)sp[i], d1, sizeof(d1)))) {
                snprintf(lb, sizeof(lb), "[crash]   stack[sp+0x%03x] = %08x  %s",
                         i * 4, (unsigned)sp[i], d1);
                host_log(lb);
                found++;
            }
        }
    }
    host_log("[crash] ===== end of report =====");
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif


/* ========================================================================
 * Stall watchdog (diagnostic).  While a long guest call is in progress,
 * a helper thread periodically samples the calling thread and logs where
 * it is, so a hang shows up in the log as a location instead of silence.
 * ======================================================================== */
#if defined(_M_ARM)
WINBASEAPI DWORD WINAPI SuspendThread(HANDLE hThread);
WINBASEAPI DWORD WINAPI ResumeThread(HANDLE hThread);
WINBASEAPI BOOL  WINAPI GetThreadContext(HANDLE hThread, LPCONTEXT lpContext);

static HANDLE g_watch_target;
static volatile LONG g_watch_stop;
static const char *g_watch_label = "";
static HANDLE g_watch_thread;

void elf_log_thread_sample(HANDLE th, const char *label)
{
    CONTEXT c;
    char lb[400], d1[96], d2[96];
    uint32_t *sp;
    MEMORY_BASIC_INFORMATION mbi;
    int i, found = 0;

    if (SuspendThread(th) == (DWORD)-1) {
        snprintf(lb, sizeof(lb), "[watch] %s: SuspendThread failed err=%u", label, (unsigned)GetLastError());
        host_log(lb);
        return;
    }
    memset(&c, 0, sizeof(c));
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (!GetThreadContext(th, &c)) {
        snprintf(lb, sizeof(lb), "[watch] %s: GetThreadContext failed err=%u", label, (unsigned)GetLastError());
        host_log(lb);
        ResumeThread(th);
        return;
    }
    /* Copy what we need while the thread is frozen, log after resuming:
       host_log takes CRT locks the frozen thread might hold. */
    {
        uint32_t words[1024];
        int nwords = 0;
        sp = (uint32_t*)(uintptr_t)(c.Sp & ~3u);
        if (VirtualQuery(sp, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
            uint32_t *end = (uint32_t*)((uint8_t*)mbi.BaseAddress + mbi.RegionSize);
            for (i = 0; i < 1024 && sp + i < end; i++) words[nwords++] = sp[i];
        }
        ResumeThread(th);

        elf_describe_addr((uintptr_t)c.Pc, d1, sizeof(d1));
        elf_describe_addr((uintptr_t)c.Lr, d2, sizeof(d2));
        snprintf(lb, sizeof(lb), "[watch] %s: pc=%08x (%s) lr=%08x (%s) sp=%08x cpsr=%08x",
                 label, (unsigned)c.Pc, d1, (unsigned)c.Lr, d2, (unsigned)c.Sp, (unsigned)c.Cpsr);
        host_log(lb);
        for (i = 0; i < nwords && found < 14; i++) {
            if (addr_in_guest_image(words[i]) && elf_describe_addr((uintptr_t)words[i], d1, sizeof(d1))) {
                snprintf(lb, sizeof(lb), "[watch]   stack[sp+0x%03x] = %08x  %s", i * 4, (unsigned)words[i], d1);
                host_log(lb);
                found++;
            }
        }
    }
}

/* Cheap sample: just pc/lr of the watched thread. */
static void watch_quick_sample(HANDLE th, DWORD t0)
{
    CONTEXT c;
    char lb[300], d1[96], d2[96];
    if (SuspendThread(th) == (DWORD)-1) return;
    memset(&c, 0, sizeof(c));
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (!GetThreadContext(th, &c)) { ResumeThread(th); return; }
    ResumeThread(th);
    elf_describe_addr((uintptr_t)c.Pc, d1, sizeof(d1));
    elf_describe_addr((uintptr_t)c.Lr, d2, sizeof(d2));
    snprintf(lb, sizeof(lb), "[watch] +%ums pc=%08x (%s) lr=%08x (%s) sp=%08x %s",
             (unsigned)(GetTickCount() - t0), (unsigned)c.Pc, d1, (unsigned)c.Lr, d2,
             (unsigned)c.Sp, (c.Cpsr & 0x20) ? "T" : "A");
    host_log(lb);
}

static DWORD WINAPI watch_thread_main(LPVOID p)
{
    int n;
    DWORD t0 = GetTickCount();
    (void)p;
#ifdef PHOENICIA_WATCH_DENSE
    /* dense phase: a sample every 10 ms for the first 1.5 s.  This is what
       located the unprobed 100 KB stack frame that killed the process
       without an exception; enable it again for the next silent death. */
    for (n = 0; n < 150 && !g_watch_stop; n++) {
        Sleep(10);
        if (g_watch_stop) break;
        watch_quick_sample(g_watch_target, t0);
    }
#else
    (void)t0; (void)watch_quick_sample;
#endif
    for (n = 0; n < 12 && !g_watch_stop; n++) {
        int k;
        for (k = 0; k < 40 && !g_watch_stop; k++) Sleep(100);     /* 4 s */
        if (g_watch_stop) break;
        elf_log_thread_sample(g_watch_target, g_watch_label);
        elf_a2t_log_stats();
    }
    return 0;
}

void elf_watch_begin(const char *label)
{
    g_watch_label = label;
    g_watch_stop = 0;
#ifdef PHOENICIA_TRACE_IMPORTS
    elf_trace_imports(1);
#endif
    g_watch_target = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                         &g_watch_target, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        host_log("[watch] DuplicateHandle failed");
        return;
    }
    g_watch_thread = CreateThread(NULL, 0, watch_thread_main, NULL, 0, NULL);
    if (!g_watch_thread) host_log("[watch] CreateThread failed");
}

void elf_watch_end(void)
{
    InterlockedExchange(&g_watch_stop, 1);
    elf_trace_imports(0);
    if (g_watch_thread) {
        WaitForSingleObjectEx(g_watch_thread, 2000, FALSE);
        CloseHandle(g_watch_thread);
        g_watch_thread = NULL;
    }
    if (g_watch_target) { CloseHandle(g_watch_target); g_watch_target = NULL; }
}
#else
void elf_watch_begin(const char *label) { (void)label; }
void elf_watch_end(void) {}
#endif

static void install_crash_handler(void)
{
#if defined(_M_ARM)
    static int s_installed = 0;
    if (!s_installed) {
        s_installed = 1;
        if (AddVectoredExceptionHandler(1, elf_vectored_handler))
            host_log("[elf] vectored crash handler installed");
        else
            host_log("[elf] AddVectoredExceptionHandler FAILED");
    }
#endif
}

/* Can this process execute code it wrote into memory itself?  The whole
 * loader depends on it, and a locked-down WP8.1 process may refuse.  Run a
 * two-instruction Thumb function from (a) an RWX page and (b) a page that
 * was written RW and then flipped to RX, and report what happens.
 * Returns 1 if RWX execution works, 2 if only RW->RX works, 0 if neither. */
static int exec_probe_page(DWORD alloc_protect, DWORD final_protect, const char *label)
{
#if defined(_M_ARM)
    typedef int (*probe_fn)(void);
    char lb[200];
    uint16_t *code;
    int result = -1, ok = 0;
    DWORD oldp = 0;
    MEMORY_BASIC_INFORMATION mbi;

    /* the RWX page is got the way the image and the thunks get theirs */
    if (alloc_protect == PAGE_EXECUTE_READWRITE)
        code = (uint16_t*)exec_alloc(4096, "exec probe");
    else
        code = (uint16_t*)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, alloc_protect);
    if (!code) {
        snprintf(lb, sizeof(lb), "[elf] exec probe (%s): VirtualAlloc(protect=%x) failed err=%u",
                 label, (unsigned)alloc_protect, (unsigned)GetLastError());
        host_log(lb);
        return 0;
    }
    code[0] = 0x202A;   /* movs r0, #42 */
    code[1] = 0x4770;   /* bx   lr      */
    if (final_protect != alloc_protect) {
        if (!VirtualProtect(code, 4096, final_protect, &oldp)) {
            snprintf(lb, sizeof(lb), "[elf] exec probe (%s): VirtualProtect(%x) failed err=%u",
                     label, (unsigned)final_protect, (unsigned)GetLastError());
            host_log(lb);
            VirtualFree(code, 0, MEM_RELEASE);
            return 0;
        }
    }
    FlushInstructionCache(GetCurrentProcess(), code, 4096);
    memset(&mbi, 0, sizeof(mbi));
    VirtualQuery(code, &mbi, sizeof(mbi));
    snprintf(lb, sizeof(lb), "[elf] exec probe (%s): page %p protect=%x, calling...",
             label, (void*)code, (unsigned)mbi.Protect);
    host_log(lb);

    __try {
        result = ((probe_fn)((uintptr_t)code | 1))();
        ok = (result == 42);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        snprintf(lb, sizeof(lb), "[elf] exec probe (%s): FAULTED with exception %08x",
                 label, (unsigned)GetExceptionCode());
        host_log(lb);
        ok = 0;
    }
    snprintf(lb, sizeof(lb), "[elf] exec probe (%s): %s (returned %d)",
             label, ok ? "OK" : "FAILED", result);
    host_log(lb);
    VirtualFree(code, 0, MEM_RELEASE);
    return ok;
#else
    (void)alloc_protect; (void)final_protect; (void)label;
    return 1;
#endif
}

static int g_exec_mode = -1;   /* -1 unknown, 0 none, 1 RWX ok, 2 RW->RX only */

static int exec_probe(void)
{
    if (g_exec_mode >= 0) return g_exec_mode;
    g_diag_stage = "exec probe";
    if (exec_probe_page(PAGE_EXECUTE_READWRITE, PAGE_EXECUTE_READWRITE, "RWX"))
        g_exec_mode = 1;
    else if (exec_probe_page(PAGE_READWRITE, PAGE_EXECUTE_READ, "RW->RX"))
        g_exec_mode = 2;
    else
        g_exec_mode = 0;
    g_diag_stage = "idle";
    return g_exec_mode;
}


/* ========================================================================
 * ARM-mode capability probe (diagnostic).
 * WP8.1 officially only supports Thumb-2.  Find out empirically what
 * happens when user code runs in ARM (A32) state: plain execution, long
 * loops (interrupt survival), page faults, undefined instructions, and
 * whether an exception taken in ARM state can be resumed.
 * ======================================================================== */
#if defined(_M_ARM) && defined(PHOENICIA_ARM_PROBE)
static int      g_ap_exc;
static int      g_ap_action;
static uint32_t g_ap_redirect;
static int      g_ap_thumb_pc_odd = -1;
static const char *g_ap_label = "";

static LONG arm_probe_filter(EXCEPTION_POINTERS *ep)
{
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    CONTEXT *c = ep->ContextRecord;
    char lb[320];

    if (g_ap_action == 5) {            /* quiet Thumb skip (timing) */
        c->Pc += 2;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    g_ap_exc++;
    snprintf(lb, sizeof(lb),
             "[armprobe] %s: EXC#%d code=%08x addr=%p pc=%08x lr=%08x sp=%08x cpsr=%08x r0=%08x r1=%08x np=%u i0=%08x i1=%08x",
             g_ap_label, g_ap_exc, (unsigned)er->ExceptionCode, er->ExceptionAddress,
             (unsigned)c->Pc, (unsigned)c->Lr, (unsigned)c->Sp, (unsigned)c->Cpsr,
             (unsigned)c->R0, (unsigned)c->R1, (unsigned)er->NumberParameters,
             er->NumberParameters > 0 ? (unsigned)er->ExceptionInformation[0] : 0,
             er->NumberParameters > 1 ? (unsigned)er->ExceptionInformation[1] : 0);
    host_log(lb);
    if (g_ap_exc > 3) return EXCEPTION_EXECUTE_HANDLER;

    switch (g_ap_action) {
    case 1:  /* skip one ARM instruction, stay in ARM state */
        c->Pc = (c->Pc & ~1u) + 4;
        return EXCEPTION_CONTINUE_EXECUTION;
    case 2:  /* skip one 16-bit Thumb instruction */
        g_ap_thumb_pc_odd = (int)(c->Pc & 1);
        c->Pc += 2;
        return EXCEPTION_CONTINUE_EXECUTION;
    case 3:  /* touch the page r0 points at, retry in ARM state */
        *(volatile uint32_t*)(uintptr_t)c->R0 = 0;
        c->Pc &= ~1u;
        return EXCEPTION_CONTINUE_EXECUTION;
    case 4:  /* retry unchanged, pc bit0 cleared */
        c->Pc &= ~1u;
        return EXCEPTION_CONTINUE_EXECUTION;
    case 6:  /* redirect to Thumb code */
        c->Pc = g_ap_redirect | (g_ap_thumb_pc_odd == 1 ? 1u : 0u);
        c->Cpsr |= 0x20;
        return EXCEPTION_CONTINUE_EXECUTION;
    case 7:  /* retry completely unchanged */
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

typedef int (*ap_fn2)(uintptr_t a, uintptr_t b);

static int arm_probe_call(const char *label, int action, uintptr_t fn,
                          uintptr_t a, uintptr_t b)
{
    char lb[200];
    int r = -1;
    LARGE_INTEGER t0, t1, fq;
    g_ap_label = label;
    g_ap_action = action;
    g_ap_exc = 0;
    snprintf(lb, sizeof(lb), "[armprobe] %s: calling %08x(%08x,%08x) action=%d",
             label, (unsigned)fn, (unsigned)a, (unsigned)b, action);
    host_log(lb);
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&t0);
    __try {
        r = ((ap_fn2)fn)(a, b);
    } __except (arm_probe_filter(GetExceptionInformation())) {
        r = -999;
    }
    QueryPerformanceCounter(&t1);
    snprintf(lb, sizeof(lb), "[armprobe] %s: result=%d exceptions=%d time=%u us",
             label, r, g_ap_exc,
             (unsigned)((t1.QuadPart - t0.QuadPart) * 1000000 / fq.QuadPart));
    host_log(lb);
    return r;
}

static int __cdecl ap_thumb_callee(int x) { return x + 1; }

static void arm_mode_probe(void)
{
    static int s_done = 0;
    uint32_t *w;
    uint16_t *h;
    uint8_t *page, *fresh;
    int i;
    char lb[200];
    LARGE_INTEGER t0, t1, fq;

    if (s_done) return;
    s_done = 1;
    page = (uint8_t*)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    fresh = (uint8_t*)VirtualAlloc(NULL, 16 * 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!page || !fresh) { host_log("[armprobe] alloc failed"); return; }
    InterlockedExchange(&g_arm_probe_active, 1);
    w = (uint32_t*)page;
    h = (uint16_t*)page;

    /* 0x000 A1: mov r0,#42; bx lr */
    w[0] = 0xE3A0002A; w[1] = 0xE12FFF1E;
    /* 0x020 A2: loop r0 times */
    w[8] = 0xE1A01000; w[9] = 0xE2511001; w[10] = 0x1AFFFFFD;
    w[11] = 0xE3A0002A; w[12] = 0xE12FFF1E;
    /* 0x040 A3: str r1,[r0]; mov r0,#42; bx lr */
    w[16] = 0xE5801000; w[17] = 0xE3A0002A; w[18] = 0xE12FFF1E;
    /* 0x050 A3b: ldr r1,[r0]; mov r0,#42; bx lr */
    w[20] = 0xE5901000; w[21] = 0xE3A0002A; w[22] = 0xE12FFF1E;
    /* 0x060 A4: vmov.i32 q8,#0; mov r0,#42; bx lr */
    w[24] = 0xF2C00050; w[25] = 0xE3A0002A; w[26] = 0xE12FFF1E;
    /* 0x070 A5: udf; mov r0,#42; bx lr */
    w[28] = 0xE7F000F0; w[29] = 0xE3A0002A; w[30] = 0xE12FFF1E;
    /* 0x080 A6: push {r4,lr}; mov r4,r0; mov r0,r1; blx r4; add r0,r0,#1; pop {r4,pc} */
    w[32] = 0xE92D4010; w[33] = 0xE1A04000; w[34] = 0xE1A00001;
    w[35] = 0xE12FFF34; w[36] = 0xE2800001; w[37] = 0xE8BD8010;
    /* 0x0A0 T0: udf #0xf0; movs r0,#42; bx lr   (Thumb) */
    h[0x50] = 0xDEF0; h[0x51] = 0x202A; h[0x52] = 0x4770;
    /* 0x0B0 T1: movs r0,#43; bx lr (Thumb redirect target) */
    h[0x58] = 0x202B; h[0x59] = 0x4770;
    /* 0x0C0 A8: dual-mode trap word then mov r0,#42; bx lr (ARM) */
    w[48] = 0xE7F0DEF0; w[49] = 0xE3A0002A; w[50] = 0xE12FFF1E;
    FlushInstructionCache(GetCurrentProcess(), page, 4096);

    arm_probe_call("T0 thumb udf skip", 2, (uintptr_t)page + 0xA1, 0, 0);
    snprintf(lb, sizeof(lb), "[armprobe] thumb exception pc bit0 = %d", g_ap_thumb_pc_odd);
    host_log(lb);

    /* exception round-trip cost */
    g_ap_action = 5; g_ap_label = "timing";
    QueryPerformanceFrequency(&fq);
    QueryPerformanceCounter(&t0);
    __try {
        for (i = 0; i < 200; i++) ((ap_fn2)((uintptr_t)page + 0xA1))(0, 0);
    } __except (arm_probe_filter(GetExceptionInformation())) { }
    QueryPerformanceCounter(&t1);
    snprintf(lb, sizeof(lb), "[armprobe] 200 thumb udf round trips: %u us total",
             (unsigned)((t1.QuadPart - t0.QuadPart) * 1000000 / fq.QuadPart));
    host_log(lb);

    arm_probe_call("A1 arm mov/bx", 0, (uintptr_t)page + 0x00, 0, 0);
    arm_probe_call("A6 arm calls thumb", 0, (uintptr_t)page + 0x80,
                   (uintptr_t)&ap_thumb_callee, 40);
    arm_probe_call("A4 arm neon", 0, (uintptr_t)page + 0x60, 0, 0);
    arm_probe_call("A2 arm loop 1e4", 0, (uintptr_t)page + 0x20, 10000, 0);
    arm_probe_call("A2 arm loop 1e6", 0, (uintptr_t)page + 0x20, 1000000, 0);
    arm_probe_call("A2 arm loop 1e8", 0, (uintptr_t)page + 0x20, 100000000, 0);
    arm_probe_call("A2 arm loop 1e9", 0, (uintptr_t)page + 0x20, 1000000000, 0);
    arm_probe_call("A2 arm loop 1e9 (retry-on-fault)", 4, (uintptr_t)page + 0x20, 1000000000, 0);
    arm_probe_call("A3 arm store fresh page", 0, (uintptr_t)page + 0x40,
                   (uintptr_t)fresh + 0x0000, 0x1234);
    arm_probe_call("A3 arm store same page again", 0, (uintptr_t)page + 0x40,
                   (uintptr_t)fresh + 0x0000, 0x1234);
    arm_probe_call("A3 arm store fresh page, retry unchanged", 4, (uintptr_t)page + 0x40,
                   (uintptr_t)fresh + 0x2000, 0x1234);
    arm_probe_call("A3 arm store fresh page, touch+retry", 3, (uintptr_t)page + 0x40,
                   (uintptr_t)fresh + 0x4000, 0x1234);
    snprintf(lb, sizeof(lb), "[armprobe] fresh[0]=%08x fresh[0x2000]=%08x fresh[0x4000]=%08x",
             (unsigned)*(uint32_t*)fresh, (unsigned)*(uint32_t*)(fresh + 0x2000),
             (unsigned)*(uint32_t*)(fresh + 0x4000));
    host_log(lb);
    arm_probe_call("A3b arm load fresh page", 0, (uintptr_t)page + 0x50,
                   (uintptr_t)fresh + 0x6000, 0);
    arm_probe_call("A3b arm load fresh page, retry", 4, (uintptr_t)page + 0x50,
                   (uintptr_t)fresh + 0x8000, 0);
    arm_probe_call("A5 arm udf skip (stay ARM)", 1, (uintptr_t)page + 0x70, 0, 0);
    g_ap_redirect = (uint32_t)(uintptr_t)page + 0xB0;
    arm_probe_call("A7 arm udf -> redirect to thumb", 6, (uintptr_t)page + 0x70, 0, 0);
    arm_probe_call("A8 dual trap word in ARM -> redirect thumb", 6, (uintptr_t)page + 0xC0, 0, 0);
    arm_probe_call("A9 dual trap word in Thumb -> redirect thumb", 6, (uintptr_t)page + 0xC1, 0, 0);
    arm_probe_call("A10 arm null deref", 0, (uintptr_t)page + 0x50, 0x10, 0);

    InterlockedExchange(&g_arm_probe_active, 0);
    host_log("[armprobe] done");
}
#endif

/* Call one guest constructor, with the exception (if any) reported. */
static int call_guest_init(uintptr_t fn, const char *what)
{
    typedef void (*init_fn)(void);
    int ok = 1;
    g_diag_stage = what;
    __try {
        ((init_fn)fn)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        char lb[160];
        snprintf(lb, sizeof(lb), "[elf] %s raised exception %08x (see [crash] report above)",
                 what, (unsigned)GetExceptionCode());
        host_log(lb);
        ok = 0;
    }
    g_diag_stage = "idle";
    return ok;
}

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
    install_crash_handler();
#if defined(PHOENICIA_READ_PROBES)
    rp_arm(si);
#endif
    if (!si->is_64bit) {
        int mode = exec_probe();
#ifdef PHOENICIA_ARM_PROBE
        if (mode != 0) arm_mode_probe();
#endif
        char lb2[200];
        MEMORY_BASIC_INFORMATION mbi;

        if (VirtualQuery(si->base, &mbi, sizeof(mbi))) {
            snprintf(lb2, sizeof(lb2), "[elf] image %p: state=%x protect=%x type=%x region=%u",
                     (void*)si->base, (unsigned)mbi.State, (unsigned)mbi.Protect,
                     (unsigned)mbi.Type, (unsigned)mbi.RegionSize);
            host_log(lb2);
        }
        if (mode == 0) {
            host_log("[elf] FATAL: this process cannot execute dynamically written code "
                     "(neither RWX nor RW->RX pages run). The guest .so cannot be started.");
            set_error("executable memory not permitted on this device");
            return NULL;
        }
        if (mode == 2 || si->loaded_rw) {
            /* RWX is refused but W^X works (or the image had to be loaded
               read-write, see load_elf32): flip the whole image to RX is not
               possible (data must stay writable), so protect per page run
               using the ELF header still present at the image base. */
            const Elf32_Ehdr *eh = (const Elf32_Ehdr*)si->base;
            const Elf32_Phdr *ph = (const Elf32_Phdr*)(si->base + eh->e_phoff);
            int k;
            for (k = 0; k < eh->e_phnum; k++) {
                DWORD oldp;
                uintptr_t a, e;
                if (ph[k].p_type != PT_LOAD) continue;
                a = (uintptr_t)si->base + (ph[k].p_vaddr & ~0xFFFu);
                e = (uintptr_t)si->base + ((ph[k].p_vaddr + ph[k].p_memsz + 0xFFF) & ~0xFFFu);
                if (!VirtualProtect((void*)a, e - a,
                                    (ph[k].p_flags & PF_X) ? PAGE_EXECUTE_READ : PAGE_READWRITE,
                                    &oldp)) {
                    snprintf(lb2, sizeof(lb2), "[elf] VirtualProtect seg %d failed err=%u",
                             k, (unsigned)GetLastError());
                    host_log(lb2);
                }
            }
            FlushInstructionCache(GetCurrentProcess(), si->base, si->size);
            host_log("[elf] image re-protected W^X (RX text / RW data)");
        }

        if (si->init_func) {
            host_log("[elf] calling DT_INIT");
            if (!call_guest_init((uintptr_t)si->init_func, "DT_INIT"))
                return NULL;
            host_log("[elf] DT_INIT returned");
        }
        if (si->init_array) {
            snprintf(lb2, sizeof(lb2), "[elf] calling %u init_array entries",
                     (unsigned)si->init_array_count);
            host_log(lb2);
            for (size_t i = 0; i < si->init_array_count; i++) {
                if (si->init_array[i] && si->init_array[i] != (Elf32_Addr)-1) {
                    char lb3[160], what[48], where[96];
                    elf_describe_addr((uintptr_t)si->init_array[i], where, sizeof(where));
                    snprintf(what, sizeof(what), "init_array[%u]", (unsigned)i);
                    snprintf(lb3, sizeof(lb3), "[elf] init_array[%u] = %08x (%s) calling...",
                             (unsigned)i, (unsigned)si->init_array[i], where);
                    host_log(lb3);
                    if (!call_guest_init((uintptr_t)si->init_array[i], what))
                        return NULL;
                    snprintf(lb3, sizeof(lb3), "[elf] init_array[%u] returned", (unsigned)i);
                    host_log(lb3);
                }
            }
            host_log("[elf] init_array done");
            elf_a2t_log_stats();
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

/* ========================================================================
 * Guest-facing libdl (dlopen / dlsym / dlclose / dlerror)
 *
 * liblibdiscord_wasm_host.so locates libapp.so's entry points at run time
 * through dlopen/dlsym rather than through DT_NEEDED, so these must be
 * real.  Library names are matched by basename against what is already
 * loaded; anything else is looked for next to the first loaded library
 * (the package's Assets directory).
 * ======================================================================== */

#define GUEST_RTLD_DEFAULT ((void*)(uintptr_t)0xffffffff)   /* LP32 borg */
#define GUEST_RTLD_NEXT    ((void*)(uintptr_t)0xfffffffe)

static char g_guest_dlerror[300];
static int  g_guest_dlerror_set;
static elf_soinfo_t g_global_handle_tag;   /* dlopen(NULL) pseudo-handle */
/* The handle of a system library borg provides (libandroid.so, libmediandk.so
   ...).  dlsym on it finds only borg's own functions, as dlsym on the real
   library finds only that library's: libapp.so exports lazy stand-ins of
   some of these names (AImageReader_newWithUsage and others) that look the
   real one up by dlopen + dlsym, and must not be handed themselves. */
static elf_soinfo_t g_shim_handle_tag;

static void *guest_dlopen(const char *name, int flags)
{
    char lb[400], path[MAX_PATH];
    const char *base;
    elf_soinfo_t *h;
    int i;

    if (!name) return &g_global_handle_tag;

    base = path_basename(name);
    for (i = 0; i < MAX_LOADED; i++) {
        if (g_loaded[i].base &&
            _stricmp(path_basename(g_loaded[i].path), base) == 0) {
            g_loaded[i].ref_count++;
            snprintf(lb, sizeof(lb), "[dl] dlopen(%s) -> already loaded", name);
            host_log(lb);
            return &g_loaded[i];
        }
    }

    /* System libraries are provided by the shim, not by files. */
    if (strcmp(base, "libc.so") == 0 || strcmp(base, "libm.so") == 0 ||
        strcmp(base, "libdl.so") == 0 || strcmp(base, "liblog.so") == 0) {
        snprintf(lb, sizeof(lb), "[dl] dlopen(%s) -> shim (global scope)", name);
        host_log(lb);
        return &g_global_handle_tag;
    }
    if (strcmp(base, "libandroid.so") == 0 || strcmp(base, "libaaudio.so") == 0 ||
        strcmp(base, "libmediandk.so") == 0 || strcmp(base, "libnativewindow.so") == 0 ||
        strcmp(base, "libcamera2ndk.so") == 0) {
        snprintf(lb, sizeof(lb), "[dl] dlopen(%s) -> shim", name);
        host_log(lb);
        return &g_shim_handle_tag;
    }
    /* EGL and GLES over ANGLE, when the setting is on and ANGLE is in the
       package (borg_egl.c); otherwise there are none, as there were not */
    if (strcmp(base, "libEGL.so") == 0 || strcmp(base, "libEGL.so.1") == 0 ||
        strcmp(base, "libGLESv2.so") == 0 || strcmp(base, "libGLESv3.so") == 0) {
        extern int borg_egl_active(void);
        if (borg_egl_active()) {
            snprintf(lb, sizeof(lb), "[dl] dlopen(%s) -> shim (ANGLE)", name);
            host_log(lb);
            return &g_shim_handle_tag;
        }
    }

    path[0] = 0;
    for (i = 0; i < MAX_LOADED; i++) {
        if (g_loaded[i].base) {
            const char *b = path_basename(g_loaded[i].path);
            size_t dirlen = (size_t)(b - g_loaded[i].path);
            if (dirlen + strlen(base) + 1 < sizeof(path)) {
                memcpy(path, g_loaded[i].path, dirlen);
                strcpy(path + dirlen, base);
            }
            break;
        }
    }
    if (!path[0]) strncpy(path, name, sizeof(path) - 1), path[sizeof(path) - 1] = 0;

    snprintf(lb, sizeof(lb), "[dl] dlopen(%s) -> loading %s", name, path);
    host_log(lb);
    h = elf_dlopen(path, flags);
    if (!h) {
        snprintf(g_guest_dlerror, sizeof(g_guest_dlerror),
                 "dlopen failed: library \"%s\" not found", name);
        g_guest_dlerror_set = 1;
        host_log("[dl] dlopen FAILED");
    }
    return h;
}

static void *guest_dlsym(void *handle, const char *symbol)
{
    void *r = NULL;
    int i;

    if (!symbol) return NULL;

    if (handle == (void*)&g_shim_handle_tag) {
        r = resolve_symbol(symbol);
    } else if (handle && handle != GUEST_RTLD_DEFAULT && handle != GUEST_RTLD_NEXT &&
        handle != (void*)&g_global_handle_tag) {
        /* Only accept handles we actually issued. */
        for (i = 0; i < MAX_LOADED; i++) {
            if (handle == (void*)&g_loaded[i] && g_loaded[i].base) {
                r = elf_dlsym(&g_loaded[i], symbol);
                break;
            }
        }
    } else {
        for (i = 0; i < MAX_LOADED && !r; i++) {
            if (g_loaded[i].base)
                r = elf_dlsym(&g_loaded[i], symbol);
        }
        if (!r) r = resolve_symbol(symbol);
    }

    if (!r) {
        char lb[300];
        snprintf(g_guest_dlerror, sizeof(g_guest_dlerror),
                 "undefined symbol: %s", symbol);
        g_guest_dlerror_set = 1;
        snprintf(lb, sizeof(lb), "[dl] dlsym(%p, %s) -> NOT FOUND", handle, symbol);
        host_log(lb);
    }
    return r;
}

static int guest_dlclose(void *handle)
{
    (void)handle;   /* guest libraries stay loaded for the process lifetime */
    return 0;
}

static const char *guest_dlerror(void)
{
    if (!g_guest_dlerror_set) return NULL;
    g_guest_dlerror_set = 0;
    return g_guest_dlerror;
}

static void register_guest_libdl(void)
{
    elf_register_symbol("dlopen",  (void*)guest_dlopen);
    elf_register_symbol("dlsym",   (void*)guest_dlsym);
    elf_register_symbol("dlclose", (void*)guest_dlclose);
    elf_register_symbol("dlerror", (void*)guest_dlerror);
}
