# Performance

All measurements below come from `examples/vector_test.cpp` on a Pico 2 W
(RP2350 at the SDK's default 150 MHz) with a 7.6 GB SDHC card at 12.5 MHz SPI,
measured on 2026-12-16.

The test pushes 262,144 `uint32_t` values (1 MB, about twice the chip's SRAM)
into a `std::vector`, which lives in virtual memory through the library's
`operator new`, and then reads every element back.

- **Fill** includes the vector's growth: each time it reallocates, it copies
  the old buffer, so near the end a 512 KB and a 1 MB buffer exist at once.
  That's 786,430 VM accesses: one write per `push_back`, plus a read and a
  write per element copied.
- **Verify** is 262,144 reads in order.

Every run passed verification.

## Results

| Run | PAGE_SIZE | P_MEM (frames) | Fill | Verify |
|---|---|---|---|---|
| 1 | 1 KB | 64 KB (64) | 16.2 s | 4.6 s |
| 2 | 1 KB | 256 KB (256) | 14.0 s | 5.9 s |
| 3 | 1 KB | 256 KB (256) | 14.4 s | 5.4 s |
| 4 | 4 KB | 256 KB (64) | 7.4 s | 2.4 s |
| 5 | 8 KB | 256 KB (32) | 5.8 s | 2.2 s |
| 6 | 4 KB | 256 KB (64) | 7.8 s | 2.5 s |

Runs 3 to 6 had the counters (`vm_stats_t`); runs 2 and 3 used the same
settings, which shows the run-to-run variation. Run 6 is run 4's settings
with the inverted page table (2026-12-17; see below). The defaults are
`PAGE_SIZE=4096` and `P_MEM=262144`.

## Where the time goes

### Fill

| PAGE_SIZE | Write-backs | SD write | SD read | Emulation | Outside the handler |
|---|---|---|---|---|---|
| 1 KB | 1,795 × 5.9 ms | 10.5 s (73%) | 1.2 s (8%) | 2.1 s (15%) | 0.6 s |
| 4 KB | 451 × 8.9 ms | 4.0 s (54%) | 0.8 s (10%) | 2.1 s (28%) | 0.6 s |
| 8 KB | 227 × 10.8 ms | 2.5 s (42%) | 0.7 s (12%) | 2.1 s (35%) | 0.6 s |

### Verify

| PAGE_SIZE | Page reads | SD read | SD write | Emulation |
|---|---|---|---|---|
| 1 KB | 1,025 × 2.9 ms | 3.0 s (55%) | 1.4 s (26%) | 0.8 s (15%) |
| 4 KB | 257 × 3.8 ms | 1.0 s (40%) | 0.4 s (19%) | 0.8 s (32%) |
| 8 KB | 129 × 7.0 ms | 0.9 s (41%) | 0.3 s (14%) | 0.8 s (35%) |

"Emulation" is the time in the fault handler minus SD time. "Outside the
handler" is the test's own code plus exception entry and return.

## Findings

**Emulating one access costs about 2.6–3 µs** (roughly 400–450 cycles), no
matter the page size. This is the floor for any VM access, even to a resident
page, because the M33 can't map pages: every access faults.

**SD writes dominate at small page sizes.** Every page that gets written ends
up written to the card once (1,795 write-backs ≈ 2,048 pages created minus the
256 still resident at the end). SD cards are slow at small writes to scattered
addresses, so the cost per write grows much more slowly than its size:

| Write size | Time | Throughput |
|---|---|---|
| 1 KB | 5.9 ms | ~170 KB/s |
| 4 KB | 8.9 ms | ~450 KB/s |
| 8 KB | 10.8 ms | ~740 KB/s |

Each page is already a single multi-block command (CMD25, with an ACMD23
pre-erase hint), so the remaining cost comes from the card itself. Bigger pages
are the way to pay it less often.

**Reads are limited by the transfer at 4 KB and up.** 8 KB at 12.5 MHz takes
about 5.2 ms to clock in, close to the 7.0 ms measured, so pages bigger than
4 KB barely help reads. A faster SPI clock would.

**More frames don't help a sequential sweep larger than the frame pool.**
Going from 64 to 256 frames (runs 1 and 2) made the fill 14% faster but the
verify 27% slower. When the data is bigger than the pool and is read in order,
every page is evicted before it's used again, whatever the pool size. Worse,
verify starts with all frames dirty from the fill, so 256 frames means 256
write-backs before anything is reused, instead of 64. More frames pay off for
programs that keep coming back to a working set that fits.

**Why 4 KB is the default:** 8 KB was faster still on this test (22% on the
fill, 9% on verify), but leaves only 32 frames in 256 KB. A program that
touches more than 32 scattered places, like a hash table, a tree or several
arrays at once, would evict an 8 KB page (about 7 ms to read back) on nearly
every new spot. This test streams through memory, which favours big pages most,
so 4 KB is the safer default. Use `PAGE_SIZE=8192` for streaming workloads.

## Inverted page table (run 6)

The flat `pageTable[]` (2 bytes per virtual page: 8 KB at 16 MB, 512 KB at
1 GB) was replaced by an inverted page table: a hash from page number to a
chain of frames. It takes 256 bytes at the defaults, whatever `V_MEM` is.

| | Flat (run 4) | Inverted (run 6) |
|---|---|---|
| Fill / verify | 7.42 s / 2.39 s | 7.76 s / 2.49 s |
| Emulation per fault, fill / verify | 2.62 / 2.94 µs | 3.07 / 3.25 µs |
| Page reads, zero fills, evictions, write-backs | | identical |

The identical counters show the paging decisions didn't change. The extra
~0.4 µs per fault (about 60 cycles) is the lookups: a word access does about 6
of them, 4 of which come from `vm_load`/`vm_store` looking up the page once per
byte. Item 1 below removes most of them.

## What would help next

Using the 4 KB numbers:

1. **A cheaper fault path:** emulation is a fixed ~2 s on the fill. Ideas:
   - look up the page once per word instead of once per byte (`vm_load`/`vm_store`);
   - remember the last page used, so repeat hits skip the page-in loop;
   - run the handler and the SD driver from SRAM instead of flash, which
     avoids XIP cache misses.
2. **25 MHz SPI:** reads are now mostly transfer time.
3. **Don't write back freed pages:** pages of freed blocks that are still dirty
   get written to the card for nothing. This test frees mostly clean pages (old
   buffers are read during the copy), so the gain here is small; it matters
   more for programs that free memory without reading it.

## Reproducing

```
make flash FW=vector_test                 # or add PAGE_SIZE=... / P_MEM=...
make monitor
```

The test prints the counters for each phase. Settings passed on the `make`
command line stay in `build/pico` only until the next `make`, which goes back
to the Makefile's defaults.
