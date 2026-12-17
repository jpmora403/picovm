// Floating-point loads and stores in virtual memory (VLDR/VSTR/VLDM/VSTM):
// every S register through VLDM/VSTM, then float and double arrays through
// ordinary code. Flash with `make flash FW=fp_test`.
#include <cstring>
#include "test_util.h"

static unsigned failures;
static void check(bool ok, const char *what) {
    if (!ok) {
        printf("  FAIL: %s\n", what);
        failures++;
    }
}

int main() {
    static sd_card_t card;
    test_start("fp_test", &card);

    // 1. All 32 S registers: VLDM from VM, VSTM to VM, VLDM from VM again
    //    into SRAM copies, compare. Values are bit patterns, not arithmetic.
    uint32_t *vin = (uint32_t *)vm_malloc(32 * 4);
    uint32_t *vout = (uint32_t *)vm_malloc(32 * 4);
    static uint32_t got[32], back[32];
    for (int i = 0; i < 32; i++)
        vin[i] = 0x3F800000u + i * 0x01010101u;
    __asm volatile(
        "vldmia %[in], {s0-s31}\n"       // load all from VM
        "vstmia %[got], {s0-s31}\n"      // what the registers got, into SRAM
        "vstmia %[out], {s0-s31}\n"      // store all to VM
        : : [in] "r"(vin), [out] "r"(vout), [got] "r"(got)
        : "memory", "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10",
          "s11", "s12", "s13", "s14", "s15", "s16", "s17", "s18", "s19", "s20", "s21",
          "s22", "s23", "s24", "s25", "s26", "s27", "s28", "s29", "s30", "s31");
    memcpy(back, vout, sizeof back);
    unsigned bad = 0;
    for (int i = 0; i < 32; i++)
        bad += got[i] != 0x3F800000u + i * 0x01010101u || back[i] != got[i];
    check(bad == 0, "VLDM/VSTM of s0-s31");
    printf("VLDM/VSTM s0-s31 through VM: %u bad registers\n", bad);

    // Single VLDR/VSTR, single and double precision, with writeback forms
    float *pf = (float *)vm_malloc(16);
    double *pd = (double *)vm_malloc(32);
    float f0;
    double d0;
    pf[1] = 1.5f;
    pd[2] = -2.25;
    __asm volatile("vldr %[f], [%[p], #4]" : [f] "=t"(f0) : [p] "r"(pf) : "memory");
    __asm volatile("vldr %P[d], [%[p], #16]" : [d] "=w"(d0) : [p] "r"(pd) : "memory");
    check(f0 == 1.5f && d0 == -2.25, "VLDR single/double");
    double d1 = 3.0e100;
    __asm volatile("vstr %P[d], [%[p], #8]" : : [d] "w"(d1), [p] "r"(pd) : "memory");
    check(pd[1] == 3.0e100, "VSTR double");
    printf("VLDR/VSTR: %s\n", (f0 == 1.5f && d0 == -2.25 && pd[1] == 3.0e100) ? "ok" : "BAD");

    // 2. Arrays bigger than the page frames, through compiled code
    const int N = 128 * 1024;                     // 512 KB of float, 1 MB of double
    float *a = (float *)vm_malloc(N * sizeof(float));
    double *b = (double *)vm_malloc(N * sizeof(double));
    check(a && b, "vm_malloc arrays");
    vm_stats_reset();
    absolute_time_t t0 = get_absolute_time();
    for (int i = 0; i < N; i++) {
        a[i] = (float)i * 0.25f;
        b[i] = (double)i * 0.5;
    }
    float fs = 0;
    double ds = 0;
    for (int i = 0; i < N; i++) {
        fs += a[i] - (float)i * 0.25f;            // exact: each term is 0
        ds += b[i] - (double)i * 0.5;
        b[i] = b[i] * 2;
    }
    unsigned wrong = 0;
    for (int i = 0; i < N; i++)
        wrong += b[i] != (double)i;
    check(fs == 0 && ds == 0 && wrong == 0, "float/double arrays");
    printf("float/double arrays (%d each): %s, %u wrong\n", N,
           (fs == 0 && ds == 0 && wrong == 0) ? "ok" : "BAD", wrong);
    print_stats("arrays", absolute_time_diff_us(t0, get_absolute_time()));

    printf("\n%s: %u failures\n", failures ? "FAIL" : "PASS", failures);
    halt();
}
