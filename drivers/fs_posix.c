// newlib's system calls on FatFs, so the C library's file functions work on
// the SD card unchanged: fopen/fread/fwrite/fseek/ftell/fclose/fprintf/...,
// open/read/write/lseek/close, stat/fstat, remove/unlink, rename, mkdir.
//
// The Pico SDK defines these calls as weak placeholders (stdin/stdout only);
// these strong definitions replace them. sd_diskio_attach() references this
// file, so the linker always includes it with the disk layer.
//
// fds 0-2 stay the console (USB/UART stdio, as in the SDK); files get 3 and
// up. Paths are FatFs paths: "/dir/file.txt" or "file.txt" (no current
// directory, so both are from the root). Not thread- or interrupt-safe, like
// FatFs itself in this configuration.

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include "sd_diskio.h"
#include "fs_posix.h"
#if LIB_PICO_STDIO
#include "pico/stdio.h"
#include "pico/time.h"
#endif

#ifndef FS_MAX_OPEN
#define FS_MAX_OPEN 8           // files open at once
#endif
#define FD_FIRST 3

typedef struct {
    FIL *fil;                   // NULL = free slot; allocated on open (SRAM heap)
    bool append;                // O_APPEND: every write goes to the end
} fd_entry_t;

static fd_entry_t fds[FS_MAX_OPEN];

void fs_posix_reset(void) {
    for (int i = 0; i < FS_MAX_OPEN; i++) {
        if (fds[i].fil) {
            f_close(fds[i].fil);
            free(fds[i].fil);
            fds[i].fil = NULL;
        }
    }
}

FIL *fs_posix_file(int fd) {
    unsigned i = (unsigned)(fd - FD_FIRST);
    return i < FS_MAX_OPEN ? fds[i].fil : NULL;
}

static int fs_errno(FRESULT r) {
    switch (r) {
    case FR_NO_FILE:
    case FR_NO_PATH:             return ENOENT;
    case FR_EXIST:               return EEXIST;
    case FR_DENIED:              return EACCES;   // also: directory not empty, disk full on create
    case FR_INVALID_NAME:
    case FR_INVALID_PARAMETER:
    case FR_INVALID_OBJECT:      return EINVAL;
    case FR_WRITE_PROTECTED:     return EROFS;
    case FR_INVALID_DRIVE:
    case FR_NOT_ENABLED:
    case FR_NO_FILESYSTEM:
    case FR_NOT_READY:           return ENODEV;
    case FR_TOO_MANY_OPEN_FILES: return EMFILE;
    case FR_NOT_ENOUGH_CORE:     return ENOMEM;
    case FR_LOCKED:              return EBUSY;
    default:                     return EIO;
    }
}

// -1 with errno set, for a FatFs failure
static int fail(FRESULT r) {
    errno = fs_errno(r);
    return -1;
}

static fd_entry_t *entry(int fd) {
    unsigned i = (unsigned)(fd - FD_FIRST);
    if (i >= FS_MAX_OPEN || !fds[i].fil) {
        errno = EBADF;
        return NULL;
    }
    return &fds[i];
}

// Run a FatFs call; if no volume is mounted yet, mount the card and retry
#define AUTOMOUNT(call) ({                                          \
    FRESULT r_ = (call);                                            \
    if (r_ == FR_NOT_ENABLED && sd_diskio_automount() == FR_OK)     \
        r_ = (call);                                                \
    r_; })

int _open(const char *path, int flags, ...) {
    BYTE mode = 0;
    switch (flags & O_ACCMODE) {
    case O_RDONLY: mode = FA_READ; break;
    case O_WRONLY: mode = FA_WRITE; break;
    default:       mode = FA_READ | FA_WRITE; break;
    }
    if (flags & O_CREAT)
        mode |= (flags & O_EXCL) ? FA_CREATE_NEW
              : (flags & O_TRUNC) ? FA_CREATE_ALWAYS : FA_OPEN_ALWAYS;
    // else FA_OPEN_EXISTING (0)

    int slot = -1;
    for (int i = 0; i < FS_MAX_OPEN && slot < 0; i++)
        if (!fds[i].fil)
            slot = i;
    if (slot < 0) {
        errno = EMFILE;
        return -1;
    }
    FIL *f = malloc(sizeof(FIL));
    if (!f) {
        errno = ENOMEM;
        return -1;
    }

    FRESULT r = AUTOMOUNT(f_open(f, path, mode));
    if (r == FR_OK && (flags & O_TRUNC) && !(mode & FA_CREATE_ALWAYS) && (mode & FA_WRITE))
        r = f_truncate(f);                         // O_TRUNC without O_CREAT
    if (r != FR_OK) {
        free(f);
        return fail(r);
    }
    fds[slot] = (fd_entry_t){ .fil = f, .append = (flags & O_APPEND) != 0 };
    return FD_FIRST + slot;
}

int _close(int fd) {
    if (fd >= 0 && fd < FD_FIRST)
        return 0;
    fd_entry_t *e = entry(fd);
    if (!e)
        return -1;
    FRESULT r = f_close(e->fil);
    free(e->fil);
    e->fil = NULL;
    return r == FR_OK ? 0 : fail(r);
}

int _read(int fd, char *buf, int len) {
#if LIB_PICO_STDIO
    if (fd == STDIN_FILENO)
        return stdio_get_until(buf, len, at_the_end_of_time);
#endif
    fd_entry_t *e = entry(fd);
    if (!e)
        return -1;
    UINT n;
    FRESULT r = f_read(e->fil, buf, (UINT)len, &n);
    return r == FR_OK ? (int)n : fail(r);
}

int _write(int fd, const char *buf, int len) {
#if LIB_PICO_STDIO
    if (fd == STDOUT_FILENO || fd == STDERR_FILENO) {
        stdio_put_string(buf, len, false, true);
        return len;
    }
#endif
    fd_entry_t *e = entry(fd);
    if (!e)
        return -1;
    FRESULT r = FR_OK;
    if (e->append)
        r = f_lseek(e->fil, f_size(e->fil));
    UINT n = 0;
    if (r == FR_OK)
        r = f_write(e->fil, buf, (UINT)len, &n);
    if (r != FR_OK)
        return fail(r);
    if (n == 0 && len > 0) {                       // card full
        errno = ENOSPC;
        return -1;
    }
    return (int)n;
}

off_t _lseek(int fd, off_t off, int whence) {
    fd_entry_t *e = entry(fd);
    if (!e)
        return -1;
    FSIZE_t base = whence == SEEK_CUR ? f_tell(e->fil)
                 : whence == SEEK_END ? f_size(e->fil) : 0;
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) {
        errno = EINVAL;
        return -1;
    }
    if (off < 0 && (FSIZE_t)-off > base) {
        errno = EINVAL;
        return -1;
    }
    FSIZE_t pos = base + off;
    if ((off_t)pos < 0) {                          // past what off_t can report
        errno = EOVERFLOW;
        return -1;
    }
    FRESULT r = f_lseek(e->fil, pos);
    if (r != FR_OK)
        return fail(r);
    // Read-only files stop at the end (FatFs extends only writable ones);
    // POSIX allows seeking past it, reads then return 0, so report pos anyway
    return (off_t)pos;
}

int _fstat(int fd, struct stat *st) {
    memset(st, 0, sizeof *st);
    if (fd >= 0 && fd < FD_FIRST) {
        st->st_mode = S_IFCHR | 0666;
        return 0;
    }
    fd_entry_t *e = entry(fd);
    if (!e)
        return -1;
    st->st_mode = S_IFREG | 0666;
    st->st_size = (off_t)f_size(e->fil);
    st->st_blksize = 512;
    st->st_nlink = 1;
    return 0;
}

int _isatty(int fd) {
    if (fd >= 0 && fd < FD_FIRST)
        return 1;
    errno = entry(fd) ? ENOTTY : EBADF;
    return 0;
}

int _stat(const char *path, struct stat *st) {
    memset(st, 0, sizeof *st);
    FILINFO fi;
    FRESULT r = AUTOMOUNT(f_stat(path, &fi));
    if (r == FR_INVALID_NAME && (!strcmp(path, "/") || !strcmp(path, ""))) {
        st->st_mode = S_IFDIR | 0777;              // f_stat can't stat the root
        return 0;
    }
    if (r != FR_OK)
        return fail(r);
    st->st_mode = (fi.fattrib & AM_DIR) ? (S_IFDIR | 0777)
                : (fi.fattrib & AM_RDO) ? (S_IFREG | 0444) : (S_IFREG | 0666);
    st->st_size = (off_t)fi.fsize;
    st->st_blksize = 512;
    st->st_nlink = 1;
    return 0;
}

int _unlink(const char *path) {
    FRESULT r = AUTOMOUNT(f_unlink(path));
    return r == FR_OK ? 0 : fail(r);
}

int _mkdir(const char *path, mode_t mode) {
    (void)mode;
    FRESULT r = AUTOMOUNT(f_mkdir(path));
    return r == FR_OK ? 0 : fail(r);
}

// newlib declares mkdir but has no implementation for this target
int mkdir(const char *path, mode_t mode) {
    return _mkdir(path, mode);
}

// newlib's rename is link + unlink, which FAT can't do: replace it. Like
// POSIX, an existing destination file is replaced.
struct _reent;
int _rename_r(struct _reent *reent, const char *from, const char *to) {
    (void)reent;
    FILINFO fi;
    FRESULT r = AUTOMOUNT(f_stat(from, &fi));
    if (r == FR_OK && strcmp(from, to) != 0) {
        r = f_rename(from, to);
        if (r == FR_EXIST && !(fi.fattrib & AM_DIR)) {
            FILINFO to_fi;
            if (f_stat(to, &to_fi) == FR_OK && (to_fi.fattrib & AM_DIR))
                return fail(FR_DENIED);            // file over a directory: EACCES (POSIX: EISDIR)
            r = f_unlink(to);
            if (r == FR_OK)
                r = f_rename(from, to);
        }
    }
    return r == FR_OK ? 0 : fail(r);
}

int _link(const char *from, const char *to) {
    (void)from;
    (void)to;
    errno = EMLINK;                                 // FAT has no hard links
    return -1;
}
