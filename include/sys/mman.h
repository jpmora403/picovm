// mmap for picovm: map a file on the SD card into virtual memory, or get
// zeroed anonymous memory. See src/vm_mmap.c for what's supported.
#ifndef PICOVM_SYS_MMAN_H
#define PICOVM_SYS_MMAN_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROT_NONE   0x0
#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4

#define MAP_SHARED     0x01
#define MAP_PRIVATE    0x02
#define MAP_FIXED      0x10
#define MAP_ANONYMOUS  0x20
#define MAP_ANON       MAP_ANONYMOUS

#define MAP_FAILED ((void *)-1)

#define MS_ASYNC       1
#define MS_INVALIDATE  2
#define MS_SYNC        4

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset);
int munmap(void *addr, size_t len);
int msync(void *addr, size_t len, int flags);

#ifdef __cplusplus
}
#endif

#endif
