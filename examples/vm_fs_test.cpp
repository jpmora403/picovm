// The VM and files on the same card: vm_init puts the swap file on the
// card's filesystem, then the test does file I/O with buffers (and a FIL)
// in virtual memory, bigger than the page frames, so the VM pages while
// FatFs uses the card. Flash with `make flash FW=vm_fs_test`.
#include <cstring>
#include "test_util.h"
#include "sd_diskio.h"

#define FILE_KB 1024
#define NAME    "/vm_fs_test.bin"

static sd_card_t card;
static unsigned failures;

static void check(bool ok, const char *what) {
    if (!ok) {
        printf("  FAIL: %s\n", what);
        failures++;
    }
}

static bool fok(FRESULT r, const char *what) {
    if (r != FR_OK)
        printf("  FAIL: %s: %s\n", what, fs_strerror(r)), failures++;
    return r == FR_OK;
}

static void list_root(void) {
    DIR d;
    FILINFO fi;
    if (!fok(f_opendir(&d, "/"), "opendir"))
        return;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0])
        printf("  %10lu  %s\n", (unsigned long)fi.fsize, fi.fname);
    f_closedir(&d);
}

int main() {
    test_start("vm_fs_test", &card);     // vm_init mounts the card, opens the swap file
    printf("Root directory:\n");
    list_root();

    // Two 1 MB buffers and the FIL in virtual memory (the frames hold 256 KB)
    uint8_t *out = (uint8_t *)vm_malloc(FILE_KB * 1024);
    uint8_t *in = (uint8_t *)vm_malloc(FILE_KB * 1024);
    FIL *f = (FIL *)vm_malloc(sizeof(FIL));
    check(out && in && f, "vm_malloc");
    if (!out || !in || !f)
        halt();
    printf("Buffers at %p and %p, FIL at %p\n", (void *)out, (void *)in, (void *)f);
    for (uint32_t i = 0; i < FILE_KB * 1024; i++)
        out[i] = (uint8_t)((i * 2654435761u) >> 24);
    memset(in, 0, FILE_KB * 1024);

    vm_stats_reset();
    absolute_time_t t0 = get_absolute_time();
    UINT n = 0;
    if (fok(f_open(f, NAME, FA_WRITE | FA_CREATE_ALWAYS), "open for write")) {
        // one big write straight from VM memory, then the rest in odd sizes
        fok(f_write(f, out, 600 * 1024, &n), "f_write 600 KB");
        check(n == 600 * 1024, "bytes written");
        for (uint32_t off = 600 * 1024; off < FILE_KB * 1024; off += n) {
            uint32_t len = FILE_KB * 1024 - off < 7777 ? FILE_KB * 1024 - off : 7777;
            if (!fok(f_write(f, out + off, len, &n), "f_write"))
                break;
        }
        fok(f_close(f), "close");
    }
    uint64_t wus = absolute_time_diff_us(t0, get_absolute_time());
    t0 = get_absolute_time();
    if (fok(f_open(f, NAME, FA_READ), "open for read")) {
        fok(f_read(f, in, FILE_KB * 1024, &n), "f_read 1 MB");
        check(n == FILE_KB * 1024, "bytes read");
        fok(f_close(f), "close");
    }
    uint64_t rus = absolute_time_diff_us(t0, get_absolute_time());
    vm_stats_t st;
    vm_stats_get(&st);
    check(memcmp(in, out, FILE_KB * 1024) == 0, "file contents");
    printf("1 MB file from and into VM buffers: write %llu ms, read %llu ms, %s\n",
           wus / 1000, rus / 1000, memcmp(in, out, FILE_KB * 1024) ? "MISMATCH" : "matches");
    printf("  meanwhile the VM: %lu faults, %lu page reads, %lu writebacks\n",
           (unsigned long)st.faults, (unsigned long)st.page_reads, (unsigned long)st.writebacks);

    fok(f_unlink(NAME), "unlink");
    vm_free(out);
    vm_free(in);
    vm_free(f);

    printf("\n%s: %u failures\n", failures ? "FAIL" : "PASS", failures);
    halt();
}
