/*
 * bionic_io.h — File I/O, mmap, directory ops → Win32 shim.
 */
#ifndef BIONIC_IO_H
#define BIONIC_IO_H

#include "bionic_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- file descriptor operations --- */
int    bionic_open(const char *pathname, int flags, ...);
int    bionic_close(int fd);
int    bionic_read(int fd, void *buf, unsigned int count);
int    bionic_write(int fd, const void *buf, unsigned int count);
bionic_off_t bionic_lseek(int fd, bionic_off_t offset, int whence);
bionic_off64_t bionic_lseek64(int fd, bionic_off64_t offset, int whence);
int    bionic_ftruncate(int fd, bionic_off_t length);
int    bionic_fsync(int fd);
int    bionic_fdatasync(int fd);
int    bionic_dup(int oldfd);
int    bionic_dup2(int oldfd, int newfd);
int    bionic_fcntl(int fd, int cmd, ...);
int    bionic_ioctl(int fd, unsigned long request, ...);
int    bionic_pipe(int pipefd[2]);

/* writev / readv */
int    bionic_writev(int fd, const struct bionic_iovec *iov, int iovcnt);
int    bionic_readv(int fd, struct bionic_iovec *iov, int iovcnt);

/* --- path operations --- */
int    bionic_access(const char *pathname, int mode);
int    bionic_unlink(const char *pathname);
int    bionic_rename(const char *oldpath, const char *newpath);
int    bionic_mkdir(const char *pathname, bionic_mode_t mode);
int    bionic_rmdir(const char *pathname);
char  *bionic_getcwd(char *buf, size_t size);
int    bionic_chdir(const char *path);
int    bionic_chmod(const char *pathname, bionic_mode_t mode);
int    bionic_link(const char *oldpath, const char *newpath);
int    bionic_symlink(const char *target, const char *linkpath);
int    bionic_readlink(const char *pathname, char *buf, size_t bufsiz);
char  *bionic_realpath(const char *path, char *resolved_path);

/* --- directory enumeration --- */
typedef struct bionic_DIR bionic_DIR;
bionic_DIR *bionic_opendir(const char *name);
struct bionic_dirent *bionic_readdir(bionic_DIR *dirp);
int bionic_closedir(bionic_DIR *dirp);
void bionic_rewinddir(bionic_DIR *dirp);

/* --- mmap --- */
void *bionic_mmap(void *addr, size_t length, int prot, int flags,
                  int fd, bionic_off_t offset);
void *bionic_mmap64(void *addr, size_t length, int prot, int flags,
                    int fd, bionic_off64_t offset);
int   bionic_munmap(void *addr, size_t length);
int   bionic_mprotect(void *addr, size_t len, int prot);
int   bionic_msync(void *addr, size_t length, int flags);

/* --- poll --- */
int bionic_poll(struct bionic_pollfd *fds, unsigned int nfds, int timeout);

/* --- misc --- */
int bionic_isatty(int fd);

/* path translation: forward slashes → backslashes, /data/data → app local */
void bionic_translate_path(const char *linux_path, wchar_t *win_path, size_t max_chars);

/* fd table management */
void bionic_io_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BIONIC_IO_H */
