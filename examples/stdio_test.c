// The C library's file functions on the SD card, unchanged: fopen/fread/
// fwrite/fseek/ftell/fprintf/fgets, open/read/lseek/close, stat, mkdir,
// rename, remove. malloc is redirected to the VM heap (CMake:
// picovm_redirect_malloc), so the big buffers live in virtual memory.
// Flash with `make flash FW=stdio_test`.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "pico/stdlib.h"
#include "vm.h"

#define DIR_T  "/stdio_test"
#define BIG    (2u << 20)             // 2 MB: 8 times the page frames

static unsigned failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("  FAIL line %d: %s (errno %d)\n", __LINE__, #c, errno); } } while (0)

static void halt(void) {
    printf("\n[halted]\n");
    fflush(stdout);
    while (true)
        sleep_ms(1000);
}

static void text_files(void) {
    printf("\n-- text: fprintf, fgets, append --\n");
    FILE *f = fopen(DIR_T "/notes.txt", "w");
    CHECK(f != NULL);
    if (!f) return;
    for (int i = 0; i < 50; i++)
        fprintf(f, "line %d, %s\n", i, i % 2 ? "odd" : "even");
    CHECK(fclose(f) == 0);

    f = fopen(DIR_T "/notes.txt", "a");
    CHECK(f != NULL);
    fputs("appended\n", f);
    fclose(f);

    f = fopen(DIR_T "/notes.txt", "r");
    CHECK(f != NULL);
    char line[64], want[64];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        if (n < 50)
            snprintf(want, sizeof want, "line %d, %s\n", n, n % 2 ? "odd" : "even");
        else
            strcpy(want, "appended\n");
        CHECK(strcmp(line, want) == 0);
        n++;
    }
    CHECK(feof(f) && n == 51);
    fclose(f);
    printf("  51 lines back, appended line last\n");
}

static void binary_files(void) {
    printf("\n-- binary: %u KB through fwrite/fread, buffers from malloc --\n", BIG / 1024);
    uint8_t *out = malloc(BIG), *in = malloc(BIG);
    CHECK(out && in);
    if (!out || !in) return;
    printf("  malloc gave %p and %p\n", (void *)out, (void *)in);
    for (uint32_t i = 0; i < BIG; i++)
        out[i] = (uint8_t)((i * 2654435761u) >> 24);

    absolute_time_t t0 = get_absolute_time();
    FILE *f = fopen(DIR_T "/data.bin", "wb");
    CHECK(f != NULL);
    if (!f) return;
    CHECK(fwrite(out, 1, BIG, f) == BIG);
    CHECK(fclose(f) == 0);
    uint64_t wus = absolute_time_diff_us(t0, get_absolute_time());

    // The way llama2.c reads its checkpoint: size with fseek/ftell, then fread
    memset(in, 0, BIG);
    t0 = get_absolute_time();
    f = fopen(DIR_T "/data.bin", "rb");
    CHECK(f != NULL);
    if (!f) return;
    CHECK(fseek(f, 0, SEEK_END) == 0);
    long size = ftell(f);
    CHECK(size == (long)BIG);
    rewind(f);
    CHECK(fread(in, 1, BIG, f) == BIG);
    CHECK(fread(in, 1, 1, f) == 0 && feof(f));
    uint64_t rus = absolute_time_diff_us(t0, get_absolute_time());
    CHECK(memcmp(in, out, BIG) == 0);
    printf("  size by ftell %ld; write %llu ms, read %llu ms, contents %s\n", size,
           wus / 1000, rus / 1000, memcmp(in, out, BIG) ? "DIFFER" : "match");

    // Random fseek + small freads
    unsigned bad = 0;
    uint32_t rng = 1;
    for (int k = 0; k < 300; k++) {
        rng = rng * 1664525u + 1013904223u;
        long off = (long)((rng >> 8) % (BIG - 64));
        uint8_t small[64];
        fseek(f, off, SEEK_SET);
        CHECK(ftell(f) == off);
        if (fread(small, 1, 64, f) != 64 || memcmp(small, out + off, 64))
            bad++;
    }
    CHECK(bad == 0);
    fclose(f);
    printf("  300 random fseek + 64-byte fread: %u bad\n", bad);

    // Update in place with "r+b"
    f = fopen(DIR_T "/data.bin", "r+b");
    CHECK(f != NULL);
    if (!f) return;
    fseek(f, 1000, SEEK_SET);
    fwrite("PATCH", 1, 5, f);
    fclose(f);
    f = fopen(DIR_T "/data.bin", "rb");
    if (!f) return;
    char got[8] = {0};
    fseek(f, 998, SEEK_SET);
    CHECK(fread(got, 1, 7, f) == 7);
    CHECK(got[0] == (char)out[998] && memcmp(got + 2, "PATCH", 5) == 0);
    fclose(f);
    printf("  r+b overwrite in the middle: %s\n", memcmp(got + 2, "PATCH", 5) ? "BAD" : "ok");

    free(out);
    free(in);
}

static void posix_calls(void) {
    printf("\n-- open/read/lseek/close, errors --\n");
    int fd = open(DIR_T "/data.bin", O_RDONLY);
    CHECK(fd >= 3);
    CHECK(lseek(fd, 0, SEEK_END) == (off_t)BIG);
    CHECK(lseek(fd, 1000, SEEK_SET) == 1000);
    char got[5];
    CHECK(read(fd, got, 5) == 5 && memcmp(got, "PATCH", 5) == 0);
    CHECK(lseek(fd, -5, SEEK_CUR) == 1000);
    struct stat st;
    CHECK(fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == (off_t)BIG);
    CHECK(close(fd) == 0);
    CHECK(close(fd) == -1 && errno == EBADF);

    errno = 0;
    CHECK(open(DIR_T "/missing", O_RDONLY) == -1 && errno == ENOENT);
    CHECK(fopen(DIR_T "/missing", "r") == NULL && errno == ENOENT);
    CHECK(open(DIR_T "/data.bin", O_WRONLY | O_CREAT | O_EXCL, 0666) == -1 && errno == EEXIST);

    fd = open(DIR_T "/trunc.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    CHECK(write(fd, "0123456789", 10) == 10);
    close(fd);
    fd = open(DIR_T "/trunc.txt", O_WRONLY | O_TRUNC);
    CHECK(write(fd, "ab", 2) == 2);
    close(fd);
    CHECK(stat(DIR_T "/trunc.txt", &st) == 0 && st.st_size == 2);

    // Running out of descriptors
    int open_fds[12], n = 0, last = 0;
    while (n < 12 && (last = open(DIR_T "/trunc.txt", O_RDONLY)) >= 0)
        open_fds[n++] = last;
    CHECK(last == -1 && errno == EMFILE);
    while (n)
        close(open_fds[--n]);
    printf("  open/read/lseek/fstat ok, ENOENT/EEXIST/EBADF/EMFILE as expected\n");
}

static void directories(void) {
    printf("\n-- stat, mkdir, rename, remove --\n");
    struct stat st;
    CHECK(stat(DIR_T, &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(stat("/", &st) == 0 && S_ISDIR(st.st_mode));
    CHECK(mkdir(DIR_T "/sub", 0777) == 0);
    CHECK(mkdir(DIR_T "/sub", 0777) == -1 && errno == EEXIST);
    CHECK(rename(DIR_T "/notes.txt", DIR_T "/sub/moved.txt") == 0);
    CHECK(stat(DIR_T "/notes.txt", &st) == -1 && errno == ENOENT);
    CHECK(stat(DIR_T "/sub/moved.txt", &st) == 0 && st.st_size > 0);
    // rename over an existing file replaces it
    CHECK(rename(DIR_T "/trunc.txt", DIR_T "/sub/moved.txt") == 0);
    CHECK(stat(DIR_T "/sub/moved.txt", &st) == 0 && st.st_size == 2);

    CHECK(remove(DIR_T "/sub/moved.txt") == 0);
    CHECK(remove(DIR_T "/sub") == 0);
    CHECK(remove(DIR_T "/data.bin") == 0);
    CHECK(remove(DIR_T) == 0);
    CHECK(stat(DIR_T, &st) == -1 && errno == ENOENT);
    printf("  done, test folder removed\n");
}

int main(void) {
    stdio_init_all();
    while (!stdio_usb_connected())
        sleep_ms(100);
    sleep_ms(100);
    printf("\n== stdio_test ==\n");

    static sd_card_t card;
    sd_config_t cfg = SD_CONFIG_DEFAULT;
    if (sd_init(&card, &cfg) != SD_OK || vm_init(&card) != VM_OK) {
        printf("sd_init or vm_init failed\n");
        halt();
    }

    struct stat st;
    if (stat(DIR_T, &st) != 0)
        CHECK(mkdir(DIR_T, 0777) == 0);
    text_files();
    binary_files();
    posix_calls();
    directories();

    vm_stats_t vs;
    vm_stats_get(&vs);
    printf("\nVM over the whole run: %lu faults, %lu page reads, %lu writebacks\n",
           (unsigned long)vs.faults, (unsigned long)vs.page_reads, (unsigned long)vs.writebacks);
    printf("\n%s: %u failures\n", failures ? "FAIL" : "PASS", failures);
    halt();
}
