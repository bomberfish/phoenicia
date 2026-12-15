/*
 * borg_loader.h — ARM ELF loader for Windows Phone 8.1.
 * Loads armeabi-v7a .so files, performs relocations, resolves
 * symbols against borg's tables.
 */
#ifndef BORG_LOADER_H
#define BORG_LOADER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque handle to a loaded ELF library */
typedef struct elf_soinfo elf_soinfo_t;

/* Load an ARM ELF .so from a file path.
 * Returns a handle, or NULL on failure (check elf_loader_error()). */
elf_soinfo_t *elf_dlopen(const char *path, int flags);

/* Look up a symbol in a loaded library.
 * Returns the relocated address, or NULL if not found. */
void *elf_dlsym(elf_soinfo_t *handle, const char *symbol);

/* Close / unload a library. */
int elf_dlclose(elf_soinfo_t *handle);

/* Log how often guest ARM-state code had to be recovered (see arm2thumb.h). */
void elf_a2t_log_stats(void);

/* Diagnostic: while a long guest call runs on this thread, log where it is
 * every few seconds (see elf_watch_begin in borg_loader.c). */
void elf_watch_begin(const char *label);
void elf_watch_end(void);

/* Return the last error string. */
const char *elf_dlerror(void);

/* Register a symbol table for resolution.
 * The loader checks registered tables when the .so imports a symbol.
 * name_prefix can be NULL (matches all), or e.g. "pthread_" to scope. */
typedef struct {
    const char *name;
    void       *addr;
} elf_symbol_entry_t;

void elf_register_symbols(const elf_symbol_entry_t *table, size_t count);

/* Register a single override symbol. */
void elf_register_symbol(const char *name, void *addr);

/* Call JNI_OnLoad equivalent in the .so if present.
 * We pass a fake JavaVM* that routes to our bridge. */
int elf_call_jni_onload(elf_soinfo_t *handle, void *fake_jvm);

/* Initialize the ELF loader subsystem. */
void elf_loader_init(void);

/* Describe an address as "<lib>+0xOFFSET" if it lies inside a loaded guest
 * library (returns 1), or as a bare hex address otherwise (returns 0). */
int elf_describe_addr(uintptr_t addr, char *buf, size_t bufsz);

/* The first symbol of a library whose name ends in suffix (*found: its name). */
void *wp_dlsym_suffix(void *handle, const char *suffix, const char **found);

/* Where a loaded library lies: 1 and its image, or 0 when it isn't loaded. */
int elf_module_range(const char *name, uintptr_t *base, size_t *size);

/* Bionic's dl_unwind_find_exidx(): locate the .ARM.exidx table covering pc. */
void *elf_unwind_find_exidx(void *pc, int *pcount);

/* --- ELF format constants we need --- */

/* ELF header */
#define EI_NIDENT 16

typedef uint32_t Elf32_Addr;
typedef uint16_t Elf32_Half;
typedef uint32_t Elf32_Off;
typedef int32_t  Elf32_Sword;
typedef uint32_t Elf32_Word;

typedef struct {
    unsigned char e_ident[EI_NIDENT];
    Elf32_Half    e_type;
    Elf32_Half    e_machine;
    Elf32_Word    e_version;
    Elf32_Addr    e_entry;
    Elf32_Off     e_phoff;
    Elf32_Off     e_shoff;
    Elf32_Word    e_flags;
    Elf32_Half    e_ehsize;
    Elf32_Half    e_phentsize;
    Elf32_Half    e_phnum;
    Elf32_Half    e_shentsize;
    Elf32_Half    e_shnum;
    Elf32_Half    e_shstrndx;
} Elf32_Ehdr;

/* Program header */
typedef struct {
    Elf32_Word p_type;
    Elf32_Off  p_offset;
    Elf32_Addr p_vaddr;
    Elf32_Addr p_paddr;
    Elf32_Word p_filesz;
    Elf32_Word p_memsz;
    Elf32_Word p_flags;
    Elf32_Word p_align;
} Elf32_Phdr;

/* Section header */
typedef struct {
    Elf32_Word sh_name;
    Elf32_Word sh_type;
    Elf32_Word sh_flags;
    Elf32_Addr sh_addr;
    Elf32_Off  sh_offset;
    Elf32_Word sh_size;
    Elf32_Word sh_link;
    Elf32_Word sh_info;
    Elf32_Word sh_addralign;
    Elf32_Word sh_entsize;
} Elf32_Shdr;

/* Symbol table entry */
typedef struct {
    Elf32_Word    st_name;
    Elf32_Addr    st_value;
    Elf32_Word    st_size;
    unsigned char st_info;
    unsigned char st_other;
    Elf32_Half    st_shndx;
} Elf32_Sym;

/* Relocation entries */
typedef struct {
    Elf32_Addr r_offset;
    Elf32_Word r_info;
} Elf32_Rel;

typedef struct {
    Elf32_Addr  r_offset;
    Elf32_Word  r_info;
    Elf32_Sword r_addend;
} Elf32_Rela;

/* Dynamic section entry */
typedef struct {
    Elf32_Sword d_tag;
    union {
        Elf32_Word d_val;
        Elf32_Addr d_ptr;
    } d_un;
} Elf32_Dyn;

/* ELF constants */
#define ELFMAG0     0x7f
#define ELFMAG1     'E'
#define ELFMAG2     'L'
#define ELFMAG3     'F'
#define ELFCLASS32  1
#define ELFDATA2LSB 1
#define ET_DYN      3

#define EM_ARM      40

#define PT_NULL     0
#define PT_LOAD     1
#define PT_DYNAMIC  2
#define PT_NOTE     4
#define PT_ARM_EXIDX 0x70000001
#define PT_GNU_RELRO 0x6474e552

#define PF_X        0x1
#define PF_W        0x2
#define PF_R        0x4

#define SHT_DYNSYM  11

#define DT_NULL     0
#define DT_NEEDED   1
#define DT_PLTRELSZ 2
#define DT_PLTGOT   3
#define DT_HASH     4
#define DT_STRTAB   5
#define DT_SYMTAB   6
#define DT_RELA     7
#define DT_RELASZ   8
#define DT_RELAENT  9
#define DT_STRSZ    10
#define DT_SYMENT   11
#define DT_INIT     12
#define DT_FINI     13
#define DT_SONAME   14
#define DT_REL      17
#define DT_RELSZ    18
#define DT_RELENT   19
#define DT_PLTREL   20
#define DT_JMPREL   23
#define DT_INIT_ARRAY    25
#define DT_FINI_ARRAY    26
#define DT_INIT_ARRAYSZ  27
#define DT_FINI_ARRAYSZ  28
#define DT_GNU_HASH 0x6ffffef5

/* ARM relocation types */
#define R_ARM_NONE         0
#define R_ARM_ABS32        2
#define R_ARM_REL32        3
#define R_ARM_GLOB_DAT     21
#define R_ARM_JUMP_SLOT    22
#define R_ARM_RELATIVE     23
#define R_ARM_IRELATIVE    160

#define ELF32_R_SYM(info)  ((info) >> 8)
#define ELF32_R_TYPE(info)  ((unsigned char)(info))
#define ELF32_ST_BIND(info) ((info) >> 4)
#define ELF32_ST_TYPE(info) ((info) & 0xf)

#define STB_LOCAL   0
#define STB_GLOBAL  1
#define STB_WEAK    2

#define STT_NOTYPE  0
#define STT_OBJECT  1
#define STT_FUNC    2

#define SHN_UNDEF   0

#ifdef __cplusplus
}
#endif

#endif /* BORG_LOADER_H */
