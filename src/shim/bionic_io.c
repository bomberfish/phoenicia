#include "msvc_compat.h"
/*
 * bionic_io.c — File I/O, mmap, directory ops → Win32 shim.
 *
 * Maps Linux file operations to Win32 equivalents on WP8.1.
 * Uses a file descriptor table that wraps Windows HANDLEs.
 *
 * Target: ARM (armv7), MSVC (VS2013), Windows Phone 8.1
 */

#include "bionic_io.h"
#include "bionic_libc.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <memoryapi.h>
#include <stdlib.h>

#ifndef PAGE_EXECUTE_READWRITE
#define PAGE_EXECUTE_READWRITE 0x40
#endif
#ifndef PAGE_EXECUTE_READ
#define PAGE_EXECUTE_READ 0x20
#endif
#ifndef FILE_MAP_EXECUTE
#define FILE_MAP_EXECUTE 0x0020
#endif
#include <string.h>
#include <stdarg.h>

/* ======================================================================
 * File descriptor table
 * ====================================================================== */

#define MAX_FDS 1024

#define FD_TYPE_NONE   0
#define FD_TYPE_FILE   1
#define FD_TYPE_SOCKET 2
#define FD_TYPE_PIPE   3
#define FD_TYPE_DIR    4

typedef struct {
    HANDLE handle;
    int    type;
    int    flags;  /* original bionic open flags */
} fd_entry_t;

static fd_entry_t g_fds[MAX_FDS];
static CRITICAL_SECTION g_fd_lock;

static int fd_alloc(void)
{
    int i;
    EnterCriticalSection(&g_fd_lock);
    /* Skip 0,1,2 — they're stdin/stdout/stderr */
    for (i = 3; i < MAX_FDS; i++) {
        if (g_fds[i].type == FD_TYPE_NONE) {
            g_fds[i].type = FD_TYPE_FILE;  /* tentative */
            LeaveCriticalSection(&g_fd_lock);
            return i;
        }
    }
    LeaveCriticalSection(&g_fd_lock);
    return -1;
}

static void fd_free(int fd)
{
    if (fd < 0 || fd >= MAX_FDS) return;
    EnterCriticalSection(&g_fd_lock);
    g_fds[fd].type = FD_TYPE_NONE;
    g_fds[fd].handle = INVALID_HANDLE_VALUE;
    g_fds[fd].flags = 0;
    LeaveCriticalSection(&g_fd_lock);
}

/* Exported for bionic_net.c to register socket FDs */
int bionic_fd_register_socket(HANDLE h)
{
    int fd = fd_alloc();
    if (fd < 0) return -1;
    g_fds[fd].handle = h;
    g_fds[fd].type = FD_TYPE_SOCKET;
    return fd;
}

HANDLE bionic_fd_get_handle(int fd)
{
    if (fd < 0 || fd >= MAX_FDS) return INVALID_HANDLE_VALUE;
    return g_fds[fd].handle;
}

int bionic_fd_get_type(int fd)
{
    if (fd < 0 || fd >= MAX_FDS) return FD_TYPE_NONE;
    return g_fds[fd].type;
}

/* ======================================================================
 * Path translation: forward slashes → backslashes, Android paths → local
 * ====================================================================== */

/* TODO: map /data/data/com.discord → app local storage */
static const wchar_t *g_app_local_path = L"\\";

void bionic_translate_path(const char *linux_path, wchar_t *win_path, size_t max_chars)
{
    size_t i;
    int len;

    /* Handle /data/data prefix → app local storage */
    if (strncmp(linux_path, "/data/data/", 11) == 0) {
        const char *rest = linux_path + 11;
        /* Skip package name */
        const char *slash = strchr(rest, '/');
        if (slash) rest = slash + 1;
        else rest = "";

        len = _snwprintf(win_path, max_chars, L"%s%S",
                         g_app_local_path, rest);
    }
    else if (strncmp(linux_path, "/proc/", 6) == 0) {
        /* Stub /proc paths */
        _snwprintf(win_path, max_chars, L"NUL");
        return;
    }
    else {
        MultiByteToWideChar(CP_UTF8, 0, linux_path, -1,
                            win_path, (int)max_chars);
    }

    /* Forward slashes → backslashes */
    for (i = 0; win_path[i] && i < max_chars; i++) {
        if (win_path[i] == L'/') win_path[i] = L'\\';
    }
}

/* ======================================================================
 * open / close / read / write / seek
 * ====================================================================== */

int bionic_open(const char *pathname, int flags, ...)
{
    wchar_t wpath[MAX_PATH];
    DWORD access_flags = 0;
    DWORD create_disp = OPEN_EXISTING;
    DWORD share_mode = FILE_SHARE_READ | FILE_SHARE_WRITE;
    HANDLE h;
    int fd;

    bionic_translate_path(pathname, wpath, MAX_PATH);

    /* Map bionic flags to Win32 */
    if ((flags & BIONIC_O_RDWR) == BIONIC_O_RDWR) {
        access_flags = GENERIC_READ | GENERIC_WRITE;
    } else if (flags & BIONIC_O_WRONLY) {
        access_flags = GENERIC_WRITE;
    } else {
        access_flags = GENERIC_READ;
    }

    if (flags & BIONIC_O_CREAT) {
        if (flags & BIONIC_O_EXCL)
            create_disp = CREATE_NEW;
        else if (flags & BIONIC_O_TRUNC)
            create_disp = CREATE_ALWAYS;
        else
            create_disp = OPEN_ALWAYS;
    } else if (flags & BIONIC_O_TRUNC) {
        create_disp = TRUNCATE_EXISTING;
    }

    h = CreateFile2(wpath, access_flags, share_mode, create_disp, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }

    if (flags & BIONIC_O_APPEND) {
        LARGE_INTEGER zero;
        zero.QuadPart = 0;
        SetFilePointerEx(h, zero, NULL, FILE_END);
    }

    fd = fd_alloc();
    if (fd < 0) {
        CloseHandle(h);
        *bionic___errno() = BIONIC_EMFILE;
        return -1;
    }

    g_fds[fd].handle = h;
    g_fds[fd].type = FD_TYPE_FILE;
    g_fds[fd].flags = flags;
    return fd;
}

int bionic_close(int fd)
{
    if (fd < 0 || fd >= MAX_FDS || g_fds[fd].type == FD_TYPE_NONE) {
        *bionic___errno() = BIONIC_EBADF;
        return -1;
    }

    if (g_fds[fd].type == FD_TYPE_SOCKET) {
        /* Winsock closesocket — handled via net shim */
        /* TODO: call closesocket() */
    } else {
        CloseHandle(g_fds[fd].handle);
    }

    fd_free(fd);
    return 0;
}

int bionic_read(int fd, void *buf, unsigned int count)
{
    DWORD bytes_read;

    if (fd < 0 || fd >= MAX_FDS || g_fds[fd].type == FD_TYPE_NONE) {
        *bionic___errno() = BIONIC_EBADF;
        return -1;
    }

    if (g_fds[fd].type == FD_TYPE_SOCKET) {
        /* Route to Winsock recv */
        /* TODO: forward to bionic_recv */
        *bionic___errno() = BIONIC_ENOSYS;
        return -1;
    }

    if (!ReadFile(g_fds[fd].handle, buf, count, &bytes_read, NULL)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return (int)bytes_read;
}

int bionic_write(int fd, const void *buf, unsigned int count)
{
    DWORD bytes_written;

    if (fd < 0 || fd >= MAX_FDS || g_fds[fd].type == FD_TYPE_NONE) {
        *bionic___errno() = BIONIC_EBADF;
        return -1;
    }

    if (g_fds[fd].type == FD_TYPE_SOCKET) {
        /* TODO: forward to bionic_send */
        *bionic___errno() = BIONIC_ENOSYS;
        return -1;
    }

    if (fd == 1 || fd == 2) {
        /* Guest stdout/stderr (Rust panic messages, eprintln!) go to the
           host log. */
        {
            extern void host_log(const char *msg);
            char line[1024];
            size_t n = count < sizeof(line) - 16 ? count : sizeof(line) - 16;
            memcpy(line, "[guest-out] ", 12);
            memcpy(line + 12, buf, n);
            n += 12;
            while (n > 12 && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
            line[n] = 0;
            if (n > 12) host_log(line);
        }
        return (int)count;
    }

    if (!WriteFile(g_fds[fd].handle, buf, count, &bytes_written, NULL)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return (int)bytes_written;
}

bionic_off_t bionic_lseek(int fd, bionic_off_t offset, int whence)
{
    LARGE_INTEGER li, result;
    DWORD method;

    if (fd < 0 || fd >= MAX_FDS || g_fds[fd].type != FD_TYPE_FILE) {
        *bionic___errno() = BIONIC_EBADF;
        return -1;
    }

    li.QuadPart = offset;
    switch (whence) {
    case 0: method = FILE_BEGIN;   break;  /* SEEK_SET */
    case 1: method = FILE_CURRENT; break;  /* SEEK_CUR */
    case 2: method = FILE_END;     break;  /* SEEK_END */
    default:
        *bionic___errno() = BIONIC_EINVAL;
        return -1;
    }

    if (!SetFilePointerEx(g_fds[fd].handle, li, &result, method)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return (bionic_off_t)result.QuadPart;
}

bionic_off64_t bionic_lseek64(int fd, bionic_off64_t offset, int whence)
{
    LARGE_INTEGER li, result;
    DWORD method;

    if (fd < 0 || fd >= MAX_FDS || g_fds[fd].type != FD_TYPE_FILE) {
        *bionic___errno() = BIONIC_EBADF;
        return -1;
    }

    li.QuadPart = offset;
    switch (whence) {
    case 0: method = FILE_BEGIN;   break;
    case 1: method = FILE_CURRENT; break;
    case 2: method = FILE_END;     break;
    default:
        *bionic___errno() = BIONIC_EINVAL;
        return -1;
    }

    if (!SetFilePointerEx(g_fds[fd].handle, li, &result, method)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return (bionic_off64_t)result.QuadPart;
}

int bionic_ftruncate(int fd, bionic_off_t length)
{
    LARGE_INTEGER li;
    if (fd < 0 || fd >= MAX_FDS || g_fds[fd].type != FD_TYPE_FILE) {
        *bionic___errno() = BIONIC_EBADF;
        return -1;
    }
    li.QuadPart = length;
    SetFilePointerEx(g_fds[fd].handle, li, NULL, FILE_BEGIN);
    if (!SetEndOfFile(g_fds[fd].handle)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return 0;
}

int bionic_fsync(int fd)
{
    if (fd < 0 || fd >= MAX_FDS || g_fds[fd].type != FD_TYPE_FILE) {
        *bionic___errno() = BIONIC_EBADF;
        return -1;
    }
    return FlushFileBuffers(g_fds[fd].handle) ? 0 : -1;
}

int bionic_fdatasync(int fd)
{
    return bionic_fsync(fd);  /* same thing on Windows */
}

int bionic_dup(int oldfd)
{
    HANDLE new_handle;
    int newfd;
    if (oldfd < 0 || oldfd >= MAX_FDS || g_fds[oldfd].type == FD_TYPE_NONE) {
        *bionic___errno() = BIONIC_EBADF;
        return -1;
    }

    if (!DuplicateHandle(GetCurrentProcess(), g_fds[oldfd].handle,
                         GetCurrentProcess(), &new_handle,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }

    newfd = fd_alloc();
    if (newfd < 0) {
        CloseHandle(new_handle);
        *bionic___errno() = BIONIC_EMFILE;
        return -1;
    }

    g_fds[newfd].handle = new_handle;
    g_fds[newfd].type = g_fds[oldfd].type;
    g_fds[newfd].flags = g_fds[oldfd].flags;
    return newfd;
}

int bionic_dup2(int oldfd, int newfd)
{
    /* Simplified: just dup. Full dup2 semantics (targeting specific fd) is rare. */
    (void)newfd;
    return bionic_dup(oldfd);
}

int bionic_fcntl(int fd, int cmd, ...)
{
    /* Stub most fcntl ops — only F_GETFL/F_SETFL used by most code */
    (void)fd;
    switch (cmd) {
    case 3: /* F_GETFL */
        if (fd >= 0 && fd < MAX_FDS) return g_fds[fd].flags;
        return 0;
    case 4: /* F_SETFL */
        return 0;
    default:
        return 0;
    }
}

int bionic_ioctl(int fd, unsigned long request, ...)
{
    /* Stub */
    (void)fd; (void)request;
    *bionic___errno() = BIONIC_ENOSYS;
    return -1;
}

int bionic_pipe(int pipefd[2])
{
    (void)pipefd;
    *bionic___errno() = BIONIC_ENOSYS;
    return -1;
}

/* ======================================================================
 * writev / readv
 * ====================================================================== */

int bionic_writev(int fd, const struct bionic_iovec *iov, int iovcnt)
{
    int total = 0;
    int i;
    for (i = 0; i < iovcnt; i++) {
        int n = bionic_write(fd, iov[i].iov_base, iov[i].iov_len);
        if (n < 0) return n;
        total += n;
        if ((unsigned int)n < iov[i].iov_len) break;
    }
    return total;
}

int bionic_readv(int fd, struct bionic_iovec *iov, int iovcnt)
{
    int total = 0;
    int i;
    for (i = 0; i < iovcnt; i++) {
        int n = bionic_read(fd, iov[i].iov_base, iov[i].iov_len);
        if (n < 0) return n;
        total += n;
        if ((unsigned int)n < iov[i].iov_len) break;
    }
    return total;
}

/* ======================================================================
 * Path operations
 * ====================================================================== */

int bionic_access(const char *pathname, int mode)
{
    wchar_t wpath[MAX_PATH];
    DWORD attrs;
    bionic_translate_path(pathname, wpath, MAX_PATH);
    attrs = GetFileAttributesW(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    /* mode 2 (W_OK) check */
    if ((mode & 2) && (attrs & FILE_ATTRIBUTE_READONLY)) {
        *bionic___errno() = BIONIC_EACCES;
        return -1;
    }
    return 0;
}

int bionic_unlink(const char *pathname)
{
    wchar_t wpath[MAX_PATH];
    bionic_translate_path(pathname, wpath, MAX_PATH);
    if (!DeleteFileW(wpath)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return 0;
}

int bionic_rename(const char *oldpath, const char *newpath)
{
    wchar_t wold[MAX_PATH], wnew[MAX_PATH];
    bionic_translate_path(oldpath, wold, MAX_PATH);
    bionic_translate_path(newpath, wnew, MAX_PATH);
    if (!MoveFileExW(wold, wnew, MOVEFILE_REPLACE_EXISTING)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return 0;
}

int bionic_mkdir(const char *pathname, bionic_mode_t mode)
{
    wchar_t wpath[MAX_PATH];
    (void)mode;
    bionic_translate_path(pathname, wpath, MAX_PATH);
    if (!CreateDirectoryW(wpath, NULL)) {
        DWORD err = GetLastError();
        if (err == ERROR_ALREADY_EXISTS)
            return 0;
        *bionic___errno() = win32_to_bionic_errno(err);
        return -1;
    }
    return 0;
}

int bionic_rmdir(const char *pathname)
{
    wchar_t wpath[MAX_PATH];
    bionic_translate_path(pathname, wpath, MAX_PATH);
    if (!RemoveDirectoryW(wpath)) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return 0;
}

static char s_cwd[512] = "C:\\";

char *bionic_getcwd(char *buf, size_t size)
{
    if (strlen(s_cwd) >= size) {
        *bionic___errno() = 34; /* ERANGE */
        return NULL;
    }
    strncpy(buf, s_cwd, size);
    return buf;
}

int bionic_chdir(const char *path)
{
    if (!path) { *bionic___errno() = 22; return -1; }
    strncpy(s_cwd, path, sizeof(s_cwd) - 1);
    s_cwd[sizeof(s_cwd) - 1] = '\0';
    return 0;
}

int bionic_chmod(const char *pathname, bionic_mode_t mode)
{
    /* Windows doesn't have Unix permissions — stub */
    (void)pathname; (void)mode;
    return 0;
}

int bionic_link(const char *oldpath, const char *newpath)
{
    (void)oldpath; (void)newpath;
    *bionic___errno() = BIONIC_ENOSYS;
    return -1;
}

int bionic_symlink(const char *target, const char *linkpath)
{
    (void)target; (void)linkpath;
    *bionic___errno() = BIONIC_ENOSYS;
    return -1;
}

int bionic_readlink(const char *pathname, char *buf, size_t bufsiz)
{
    (void)pathname; (void)buf; (void)bufsiz;
    *bionic___errno() = BIONIC_EINVAL;
    return -1;
}

char *bionic_realpath(const char *path, char *resolved_path)
{
    wchar_t wpath[MAX_PATH], wresolved[MAX_PATH];
    char *result;

    bionic_translate_path(path, wpath, MAX_PATH);
    if (GetFullPathNameW(wpath, MAX_PATH, wresolved, NULL) == 0) {
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return NULL;
    }

    if (!resolved_path) {
        resolved_path = (char *)malloc(MAX_PATH);
        if (!resolved_path) return NULL;
    }

    WideCharToMultiByte(CP_UTF8, 0, wresolved, -1,
                        resolved_path, MAX_PATH, NULL, NULL);
    return resolved_path;
}

/* ======================================================================
 * Directory enumeration
 * ====================================================================== */

struct bionic_DIR {
    HANDLE             find_handle;
    WIN32_FIND_DATAW   find_data;
    int                first;
    struct bionic_dirent entry;
};

bionic_DIR *bionic_opendir(const char *name)
{
    bionic_DIR *dirp;
    wchar_t wpath[MAX_PATH];
    int len;

    dirp = (bionic_DIR *)calloc(1, sizeof(bionic_DIR));
    if (!dirp) return NULL;

    bionic_translate_path(name, wpath, MAX_PATH - 3);
    len = (int)wcslen(wpath);
    if (len > 0 && wpath[len - 1] != L'\\')
        wcscat(wpath, L"\\");
    wcscat(wpath, L"*");

    dirp->find_handle = FindFirstFileExW(wpath, FindExInfoStandard,
                                          &dirp->find_data,
                                          FindExSearchNameMatch,
                                          NULL, 0);
    if (dirp->find_handle == INVALID_HANDLE_VALUE) {
        free(dirp);
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return NULL;
    }

    dirp->first = 1;
    return dirp;
}

struct bionic_dirent *bionic_readdir(bionic_DIR *dirp)
{
    if (!dirp) return NULL;

    if (dirp->first) {
        dirp->first = 0;
    } else {
        if (!FindNextFileW(dirp->find_handle, &dirp->find_data))
            return NULL;
    }

    memset(&dirp->entry, 0, sizeof(dirp->entry));
    WideCharToMultiByte(CP_UTF8, 0, dirp->find_data.cFileName, -1,
                        dirp->entry.d_name, 256, NULL, NULL);

    if (dirp->find_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        dirp->entry.d_type = BIONIC_DT_DIR;
    else
        dirp->entry.d_type = BIONIC_DT_REG;

    dirp->entry.d_ino = 0;
    dirp->entry.d_off = 0;
    dirp->entry.d_reclen = sizeof(struct bionic_dirent);

    return &dirp->entry;
}

int bionic_closedir(bionic_DIR *dirp)
{
    if (!dirp) return -1;
    FindClose(dirp->find_handle);
    free(dirp);
    return 0;
}

void bionic_rewinddir(bionic_DIR *dirp)
{
    (void)dirp;
    /* TODO: re-open the find handle */
}

/* ======================================================================
 * mmap / munmap / mprotect
 * ====================================================================== */

void *bionic_mmap(void *addr, size_t length, int prot, int flags,
                  int fd, bionic_off_t offset)
{
    return bionic_mmap64(addr, length, prot, flags, fd, (bionic_off64_t)offset);
}

void *bionic_mmap64(void *addr, size_t length, int prot, int flags,
                    int fd, bionic_off64_t offset)
{
    DWORD alloc_type = MEM_RESERVE | MEM_COMMIT;
    DWORD protect;

    /* Determine page protection */
    if ((prot & BIONIC_PROT_EXEC) && (prot & BIONIC_PROT_WRITE))
        protect = PAGE_EXECUTE_READWRITE;
    else if (prot & BIONIC_PROT_EXEC)
        protect = PAGE_EXECUTE_READ;
    else if (prot & BIONIC_PROT_WRITE)
        protect = PAGE_READWRITE;
    else if (prot & BIONIC_PROT_READ)
        protect = PAGE_READONLY;
    else
        protect = PAGE_NOACCESS;

    if (flags & BIONIC_MAP_ANONYMOUS) {
        /* Anonymous mapping -> VirtualAlloc.  A PROT_NONE mapping is an
           address-space reservation (allocators and runtimes reserve far
           more than they use); committing it would count against the
           app's memory cap and get the process killed, so only reserve
           and let mprotect() commit the parts that become accessible. */
        void *p;
        if (prot == BIONIC_PROT_NONE)
            alloc_type = MEM_RESERVE;
        p = VirtualAllocEx(GetCurrentProcess(),
                           (flags & BIONIC_MAP_FIXED) ? addr : NULL,
                           length, alloc_type, protect);
        if (!p && (flags & BIONIC_MAP_FIXED) && addr) {
            /* MAP_FIXED over an existing reservation: commit in place */
            p = VirtualAllocEx(GetCurrentProcess(), addr, length, MEM_COMMIT,
                               prot == BIONIC_PROT_NONE ? PAGE_READWRITE : protect);
            if (p && prot == BIONIC_PROT_NONE) {
                DWORD oldp;
                VirtualProtect(addr, length, PAGE_NOACCESS, &oldp);
            }
        }
        if (length >= 0x100000) {
            static volatile LONG s_logged = 0;
            if (s_logged < 40) {
                extern void host_log(const char *msg);
                char lb[160];
                InterlockedIncrement(&s_logged);
                snprintf(lb, sizeof(lb), "[shim] mmap(%p, %u KB, prot=%x, flags=%x) -> %p%s",
                         addr, (unsigned)(length >> 10), prot, flags, p,
                         alloc_type == MEM_RESERVE ? " (reserved only)" : "");
                host_log(lb);
            }
        }
        if (!p) {
            *bionic___errno() = BIONIC_ENOMEM;
            return BIONIC_MAP_FAILED;
        }
        return p;
    }
    else {
        /* File-backed mapping */
        HANDLE fh, mh;
        DWORD fprotect;
        DWORD map_access;
        void *p;
        LARGE_INTEGER map_size;

        if (fd < 0 || fd >= MAX_FDS || g_fds[fd].type != FD_TYPE_FILE) {
            *bionic___errno() = BIONIC_EBADF;
            return BIONIC_MAP_FAILED;
        }
        fh = g_fds[fd].handle;

        if (prot & BIONIC_PROT_WRITE) {
            if (flags & BIONIC_MAP_PRIVATE) {
                fprotect = PAGE_WRITECOPY;
                map_access = FILE_MAP_COPY;
            } else {
                fprotect = PAGE_READWRITE;
                map_access = FILE_MAP_WRITE;
            }
        } else {
            fprotect = PAGE_READONLY;
            map_access = FILE_MAP_READ;
        }

        if (prot & BIONIC_PROT_EXEC)
            map_access |= FILE_MAP_EXECUTE;

        map_size.QuadPart = offset + length;
        mh = CreateFileMappingFromApp(fh, NULL, fprotect,
                                       (ULONG64)map_size.QuadPart, NULL);
        if (!mh) {
            *bionic___errno() = win32_to_bionic_errno(GetLastError());
            return BIONIC_MAP_FAILED;
        }

        p = MapViewOfFileFromApp(mh, map_access, (ULONG64)offset, length);
        CloseHandle(mh);

        if (!p) {
            *bionic___errno() = win32_to_bionic_errno(GetLastError());
            return BIONIC_MAP_FAILED;
        }
        return p;
    }
}

int bionic_munmap(void *addr, size_t length)
{
    MEMORY_BASIC_INFORMATION mbi;
    /*
     * We don't know if it was VirtualAlloc or MapViewOfFile.
     * Try UnmapViewOfFile first; if it fails, try VirtualFree.
     */
    if (UnmapViewOfFile(addr))
        return 0;
    /* Whole allocation: release.  Part of one (trimming a reservation):
       Windows cannot split an allocation, so just give the pages back. */
    if (VirtualQuery(addr, &mbi, sizeof(mbi)) && mbi.AllocationBase == addr) {
        MEMORY_BASIC_INFORMATION last;
        uint8_t *end = (uint8_t*)addr + length;
        if (!VirtualQuery(end, &last, sizeof(last)) || last.AllocationBase != addr) {
            if (VirtualFree(addr, 0, MEM_RELEASE))
                return 0;
        }
    }
    if (VirtualFree(addr, length, MEM_DECOMMIT))
        return 0;

    *bionic___errno() = BIONIC_EINVAL;
    return -1;
}

int bionic_mprotect(void *addr, size_t len, int prot)
{
    DWORD protect, old;

    if ((prot & BIONIC_PROT_EXEC) && (prot & BIONIC_PROT_WRITE))
        protect = PAGE_EXECUTE_READWRITE;
    else if (prot & BIONIC_PROT_EXEC)
        protect = PAGE_EXECUTE_READ;
    else if (prot & BIONIC_PROT_WRITE)
        protect = PAGE_READWRITE;
    else if (prot & BIONIC_PROT_READ)
        protect = PAGE_READONLY;
    else
        protect = PAGE_NOACCESS;

    if (protect != PAGE_NOACCESS) {
        /* the range may only be reserved so far (see bionic_mmap64) */
        VirtualAllocEx(GetCurrentProcess(), addr, len, MEM_COMMIT, protect);
    }
    if (!VirtualProtect(addr, len, protect, &old)) {
        MEMORY_BASIC_INFORMATION mbi;
        /* PROT_NONE on a range that is still only reserved is already true */
        if (protect == PAGE_NOACCESS && VirtualQuery(addr, &mbi, sizeof(mbi)) &&
            mbi.State == MEM_RESERVE)
            return 0;
        *bionic___errno() = win32_to_bionic_errno(GetLastError());
        return -1;
    }
    return 0;
}

int bionic_msync(void *addr, size_t length, int flags)
{
    (void)flags;
    return FlushViewOfFile(addr, length) ? 0 : -1;
}

/* ======================================================================
 * Misc
 * ====================================================================== */

int bionic_isatty(int fd)
{
    (void)fd;
    return 0;  /* Nothing is a TTY on WP8.1 */
}

/* ======================================================================
 * Initialization
 * ====================================================================== */

void bionic_io_init(void)
{
    int i;
    InitializeCriticalSectionEx(&g_fd_lock, 0, 0);

    for (i = 0; i < MAX_FDS; i++) {
        g_fds[i].type = FD_TYPE_NONE;
        g_fds[i].handle = INVALID_HANDLE_VALUE;
    }

    /* Reserve stdin/stdout/stderr */
    g_fds[0].type = FD_TYPE_PIPE;
    g_fds[0].handle = INVALID_HANDLE_VALUE;
    g_fds[1].type = FD_TYPE_PIPE;
    g_fds[1].handle = INVALID_HANDLE_VALUE;
    g_fds[2].type = FD_TYPE_PIPE;
    g_fds[2].handle = INVALID_HANDLE_VALUE;
}
