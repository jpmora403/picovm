// The C library's file calls on FatFs (fs_posix.c): internal hooks
#ifndef FS_POSIX_H
#define FS_POSIX_H

#include "ff.h"

#ifdef __cplusplus
extern "C" {
#endif

// The FatFs file behind a file descriptor from open/fopen (fileno), or NULL
FIL *fs_posix_file(int fd);

// Close every file opened through open/fopen (sd_diskio_attach calls it)
void fs_posix_reset(void);

#ifdef __cplusplus
}
#endif

#endif
