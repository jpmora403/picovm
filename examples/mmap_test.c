// mmap of files on the SD card, used as on a PC: open + mmap + close.
// The main file is written interleaved with another one, so it's fragmented
// on the card. Flash with `make flash FW=mmap_test`.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pico/stdlib.h"
#include "vm.h"
#include "ff.h"           // only to count the file's fragments

#define DIR_T   "/mmap_test"
#define FILE_A  DIR_T "/a.bin"
#define FILE_B  DIR_T "/b.bin"
#define FILE_F  DIR_T "/floats.bin"
#define A_SIZE  (1536u * 1024 + 123)   // 1.5 MB and a partial last page
#define PIECE   32768u

static unsigned failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("  FAIL line %d: %s (errno %d)\n", __LINE__, #c, errno); } } while (0)

static inline uint8_t pat(uint32_t off) { return (uint8_t)((off * 2654435761u) >> 24) ^ (uint8_t)(off >> 13); }
static inline uint32_t pat32(uint32_t off) {     // 4 pattern bytes, little-endian
    return pat(off) | pat(off + 1) << 8 | pat(off + 2) << 16 | (uint32_t)pat(off + 3) << 24;
}

static void halt(void) {
    printf("\n[halted]\n");
    fflush(stdout);
    while (true)
        sleep_ms(1000);
}

static void make_files(void) {
    static uint8_t buf[PIECE];
    FILE *a = fopen(FILE_A, "wb"), *b = fopen(FILE_B, "wb");
    CHECK(a && b);
    for (uint32_t off = 0; off < A_SIZE; off += PIECE) {
        uint32_t n = A_SIZE - off < PIECE ? A_SIZE - off : PIECE;
        for (uint32_t i = 0; i < n; i++)
            buf[i] = pat(off + i);
        CHECK(fwrite(buf, 1, n, a) == n);
        fflush(a);                               // allocate a's clusters now...
        memset(buf, 0xEE, PIECE);
        CHECK(fwrite(buf, 1, PIECE, b) == PIECE);
        fflush(b);                               // ...then b's, alternating
    }
    fclose(a);
    fclose(b);

    FILE *f = fopen(FILE_F, "wb");
    for (int i = 0; i < 100000; i++) {
        float v = (float)(i % 1000) * 0.5f;
        fwrite(&v, sizeof v, 1, f);
    }
    fclose(f);
}

// Every word of a mapping of FILE_A starting at file offset `off`
static unsigned verify(const uint32_t *p, uint32_t off, uint32_t len) {
    unsigned bad = 0;
    for (uint32_t i = 0; i + 4 <= len; i += 4) {
        uint32_t fo = off + i;
        uint32_t want = fo + 4 <= A_SIZE ? pat32(fo) : 0;
        if (fo < A_SIZE && fo + 4 > A_SIZE)      // the word holding the file's end
            for (uint32_t k = 0, w = 0; k < 4; k++, want = w)
                w |= (fo + k < A_SIZE ? (uint32_t)pat(fo + k) : 0) << (8 * k);
        bad += p[i / 4] != want;
    }
    return bad;
}

int main(void) {
    stdio_init_all();
    while (!stdio_usb_connected())
        sleep_ms(100);
    sleep_ms(100);
    printf("\n== mmap_test ==\n");
    static sd_card_t card;
    sd_config_t cfg = SD_CONFIG_DEFAULT;
    if (sd_init(&card, &cfg) != SD_OK || vm_init(&card) != VM_OK) {
        printf("sd_init or vm_init failed\n");
        halt();
    }
    mkdir(DIR_T, 0777);
    printf("Writing a %u-byte file in %u KB pieces, interleaved with another...\n",
           A_SIZE, PIECE / 1024);
    make_files();
    {   // how many separate runs of clusters FILE_A has on the card
        static FIL fil;
        static DWORD tbl[256] = { 256 };
        if (f_open(&fil, FILE_A, FA_READ) == FR_OK) {
            fil.cltbl = tbl;
            FRESULT r = f_lseek(&fil, CREATE_LINKMAP);
            printf("  %s: %lu fragments on the card\n", FILE_A,
                   r == FR_OK ? (unsigned long)(tbl[0] - 1) / 2 : 999ul);
            fil.cltbl = NULL;
            f_close(&fil);
        }
    }

    // 1. Whole file, read-only, fd closed right after mmap
    printf("\n-- 1. whole file, PROT_READ, MAP_PRIVATE --\n");
    int fd = open(FILE_A, O_RDONLY);
    CHECK(fd >= 0);
    uint32_t maplen = (A_SIZE + 4095) & ~4095u;   // through the end of the last page
    vm_stats_reset();
    absolute_time_t t0 = get_absolute_time();
    const uint32_t *a = mmap(NULL, A_SIZE, PROT_READ, MAP_PRIVATE, fd, 0);
    CHECK(a != MAP_FAILED);
    close(fd);
    if (a == MAP_FAILED) halt();
    unsigned bad = verify(a, 0, maplen);
    vm_stats_t st;
    vm_stats_get(&st);
    CHECK(bad == 0);
    CHECK(st.map_reads == maplen / 4096);
    printf("  at %p: %u bad words (zeros past the end included), %lu pages from the file, %llu ms\n",
           (void *)a, bad, (unsigned long)st.map_reads, absolute_time_diff_us(t0, get_absolute_time()) / 1000);
    // a second pass after the pages were evicted: read from the file again
    bad = verify(a, 0, maplen);
    CHECK(bad == 0);
    printf("  second pass: %u bad\n", bad);
    CHECK(munmap((void *)a, A_SIZE) == 0);

    // 2. Part of the file, from an offset
    printf("\n-- 2. 100 KB from offset 640 KB --\n");
    fd = open(FILE_A, O_RDONLY);
    const uint32_t *part = mmap(NULL, 100 * 1024, PROT_READ, MAP_SHARED, fd, 640 * 1024);
    CHECK(part != MAP_FAILED);
    if (part != MAP_FAILED) {
        bad = verify(part, 640 * 1024, 100 * 1024);
        CHECK(bad == 0);
        printf("  %u bad words\n", bad);
        munmap((void *)part, 100 * 1024);
    }
    close(fd);

    // 3. Writable private mapping: copy-on-write, the file doesn't change
    printf("\n-- 3. PROT_WRITE, MAP_PRIVATE: changes stay private --\n");
    fd = open(FILE_A, O_RDONLY);
    uint32_t *w = mmap(NULL, A_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    close(fd);
    CHECK(w != MAP_FAILED);
    if (w != MAP_FAILED) {
        for (uint32_t i = 0; i < A_SIZE / 4; i += 7)      // every 7th word, all pages
            w[i] = ~pat32(i * 4);
        bad = 0;
        for (uint32_t i = 0; i < A_SIZE / 4; i++)
            bad += w[i] != (i % 7 ? pat32(i * 4) : ~pat32(i * 4));
        CHECK(bad == 0);
        printf("  modified every 7th word, read back after eviction: %u bad\n", bad);
        munmap(w, A_SIZE);
    }
    FILE *f = fopen(FILE_A, "rb");
    uint32_t first[4];
    CHECK(fread(first, 4, 4, f) == 4 && first[0] == pat32(0) && first[1] == pat32(4));
    fclose(f);
    fd = open(FILE_A, O_RDONLY);
    a = mmap(NULL, A_SIZE, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    bad = verify(a, 0, maplen);
    CHECK(bad == 0);
    printf("  file unchanged; mapped again: %u bad\n", bad);
    munmap((void *)a, A_SIZE);

    // 4. Floats from a mapped file (VLDR from file-backed pages)
    printf("\n-- 4. float array from a mapped file --\n");
    fd = open(FILE_F, O_RDONLY);
    struct stat sb;
    fstat(fd, &sb);
    const float *fl = mmap(NULL, sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    CHECK(fl != MAP_FAILED);
    double sum = 0, want = 0;
    for (int i = 0; i < 100000; i++) {
        sum += fl[i];
        want += (float)(i % 1000) * 0.5f;
    }
    CHECK(sum == want);
    printf("  sum of %ld floats: %.1f (expected %.1f)\n", (long)(sb.st_size / 4), sum, want);
    munmap((void *)fl, sb.st_size);

    // 5. Anonymous memory
    printf("\n-- 5. MAP_ANONYMOUS --\n");
    uint32_t *z = mmap(NULL, 512 * 1024, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(z != MAP_FAILED);
    unsigned nonzero = 0;
    for (uint32_t i = 0; i < 512 * 1024 / 4; i++) {
        nonzero += z[i] != 0;
        z[i] = i;
    }
    for (uint32_t i = 0; i < 512 * 1024 / 4; i++)
        nonzero += z[i] != i;
    CHECK(nonzero == 0);
    printf("  512 KB zeroed and writable: %s\n", nonzero ? "BAD" : "ok");
    munmap(z, 512 * 1024);

    // 6. Errors
    printf("\n-- 6. errors --\n");
    fd = open(FILE_A, O_RDONLY);
    errno = 0;
    CHECK(mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 100) == MAP_FAILED && errno == EINVAL);
    CHECK(mmap(NULL, 0, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED && errno == EINVAL);
    CHECK(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED && errno == ENOTSUP);
    close(fd);
    CHECK(mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED && errno == EBADF);
    fd = open(FILE_B, O_WRONLY);
    CHECK(mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED && errno == EACCES);
    close(fd);
    CHECK(munmap((void *)(uintptr_t)(VM_BASE + 4096), 4096) == -1 && errno == EINVAL);
    printf("  EINVAL, ENOTSUP, EBADF, EACCES as expected\n");

    remove(FILE_A);
    remove(FILE_B);
    remove(FILE_F);
    remove(DIR_T);
    printf("\n%s: %u failures\n", failures ? "FAIL" : "PASS", failures);
    halt();
}
