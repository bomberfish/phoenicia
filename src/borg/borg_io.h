/*
 * borg_io.h — File I/O, mmap, directory ops → Win32 shim.
 */
#ifndef BORG_IO_H
#define BORG_IO_H

#include "borg_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- file descriptor operations --- */
int    borg_open(const char *pathname, int flags, ...);
int    borg_close(int fd);
int    borg_read(int fd, void *buf, unsigned int count);
int    borg_write(int fd, const void *buf, unsigned int count);
borg_off_t borg_lseek(int fd, borg_off_t offset, int whence);
borg_off64_t borg_lseek64(int fd, borg_off64_t offset, int whence);
int    borg_ftruncate(int fd, borg_off_t length);
int    borg_fsync(int fd);
int    borg_fdatasync(int fd);
int    borg_dup(int oldfd);
int    borg_dup2(int oldfd, int newfd);
int    borg_fcntl(int fd, int cmd, ...);
int    borg_ioctl(int fd, unsigned long request, ...);
int    borg_pipe(int pipefd[2]);

/* writev / readv */
int    borg_writev(int fd, const struct borg_iovec *iov, int iovcnt);
int    borg_readv(int fd, struct borg_iovec *iov, int iovcnt);

/* --- path operations --- */
int    borg_access(const char *pathname, int mode);
int    borg_unlink(const char *pathname);
int    borg_rename(const char *oldpath, const char *newpath);
int    borg_mkdir(const char *pathname, borg_mode_t mode);
int    borg_rmdir(const char *pathname);
char  *borg_getcwd(char *buf, size_t size);
int    borg_chdir(const char *path);
int    borg_chmod(const char *pathname, borg_mode_t mode);
int    borg_link(const char *oldpath, const char *newpath);
int    borg_symlink(const char *target, const char *linkpath);
int    borg_readlink(const char *pathname, char *buf, size_t bufsiz);
char  *borg_realpath(const char *path, char *resolved_path);

/* --- directory enumeration --- */
typedef struct borg_DIR borg_DIR;
borg_DIR *borg_opendir(const char *name);
struct borg_dirent *borg_readdir(borg_DIR *dirp);
int borg_closedir(borg_DIR *dirp);
void borg_rewinddir(borg_DIR *dirp);

/* --- mmap --- */
void *borg_mmap(void *addr, size_t length, int prot, int flags,
                  int fd, borg_off_t offset);
void *borg_mmap64(void *addr, size_t length, int prot, int flags,
                    int fd, borg_off64_t offset);
int   borg_munmap(void *addr, size_t length);
int   borg_mprotect(void *addr, size_t len, int prot);
int   borg_msync(void *addr, size_t length, int flags);

/* --- poll --- */
int borg_poll(struct borg_pollfd *fds, unsigned int nfds, int timeout);

/* The folder the guest's own files go to: what it opens under
 * /data/data/<package>/ lands in <dir>\guest from then on, and
 * /proc/self/cmdline names the process "com.discord".  UTF-8. */
void borg_set_guest_data_dir(const char *utf8_dir);

/* --- misc --- */
int borg_isatty(int fd);

/* path translation: forward slashes → backslashes, /data/data → app local */
void borg_translate_path(const char *linux_path, wchar_t *win_path, size_t max_chars);

/* fd table management */
void borg_io_init(void);

#ifdef __cplusplus
}
#endif

#endif /* BORG_IO_H */
