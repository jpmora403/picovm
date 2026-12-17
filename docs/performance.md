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
| 7 | 4 KB | 256 KB (64) | 7.2 s | 2.6 s |
| 8 | 4 KB | 256 KB (64) | 7.2 s | 2.4 s |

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

## Two-region heap (run 7)

The heap was split into a small-object region (64-byte chunks) and a
page-granular large region (4 KB chunks), so its bitmaps take 33 KB at 16 MB
instead of 64 KB, and 95 KB at 1 GB instead of 4 MB. Emulation per fault was
identical to run 6. The fill/verify differences are within SD noise: the time
per write-back varied from 7.7 to 8.8 ms between the runs. The vector's buffers
are now page-aligned, so the 1 MB buffer spans 256 pages instead of 257.

## Dropping freed pages (run 8)

`vm_free` now drops the pages that lay entirely inside the freed block: no
write-back, and their `written` bits are cleared so the next use starts as
zeros. On this test the fill's write-backs went from 451 to 388 (127 pages
dropped), with no measurable change in time. Most freed pages are clean here,
because the vector reads its old buffer while copying it. The 1 GB test below
benefits much more.

## 1 GB of virtual memory

`examples/gb_test.cpp` with `V_MEM=1073741824` (2026-12-17). Filling 1 GB would
mean about 262,000 write-backs, over an hour, so the test uses the whole range
sparsely:

1. **Large blocks:** allocate the whole range (65 blocks, 1024 MB,
   `0x60000000–0x9FFFFFFF`), write one word in every megabyte and the last word
   of each block, then check them all, including the last word of the range.
2. **Small objects:** 6,000 objects of 16–512 bytes. Free half, reallocate them,
   check both halves.
3. **Largest block:** a `VM_SIZE` block must fail. The largest that fits is
   1016 MB (the whole large region); write and check one word per megabyte.

| Phase | Before dropping freed pages | After |
|---|---|---|
| 1. Large blocks | 16.5 s | 16.3 s |
| 2. Small objects | 12.4 s | 12.3 s |
| 3. Largest block | 22.2 s (2,034 page reads, 0 zero fills) | **15.3 s** (1,017 page reads, 1,017 zero fills) |
| Total | 51 s | **43 s** |

Both runs passed. Before the change, phase 3's pages were read back from the
card with phase 1's leftover contents before being overwritten; now they start
as zeros.

Each touched page costs about one write-back and one read, because the test
touches far more pages (1,089) than there are frames (64). Reads spread over
the 1 GB range took 5.6–6.8 ms per 4 KB page, against 3.7–4.0 ms within 16 MB:
the card is slower at reads scattered over a large area.

SRAM at 1 GB: the library uses about 383 KB (256 KB of frames, 95 KB of heap
bitmaps, 32 KB of `written` bits, the 256-byte page table). With the test's own
36 KB of arrays, the firmware's static RAM is 434 KB out of 512 KB.

## Swap file, FP loads/stores (2026-12-17)

Pages now live in `/picovm.swp` on the card's FAT32 filesystem instead of at
block 0 of the raw card. Paging addresses the file's blocks directly, so the
fault path is unchanged: `vector_test` 7.1–7.5 s fill / 2.5–2.6 s verify, and
`gb_test` 44 s at 1 GB, both within the usual SD variation. `vm_init` takes
about 30 ms when the swap file already exists.

Floating-point loads/stores (`VLDR`/`VSTR`/`VLDM`/`VSTM`) cost more to emulate:
3.65 µs per fault in `fp_test` against about 3.1 µs for integer ones, because
the entry stub saves and restores the FP registers around the handler. Only
FP faults pay this. The check that tells them apart costs a few cycles on
every fault.

FatFs with buffers in virtual memory (`vm_fs_test`): 1 MB written in 6.3 s and
read in 5.7 s, against 1.9 s / 1.75 s with SRAM buffers (`fs_test`). The data
goes through a 2 KB SRAM buffer, one fault per word.

## C library file functions (stdio_test)

`fwrite` of 2 MB from a `malloc`'d buffer in virtual memory: 10.9 s; `fread`
of it back into another: 15.8 s (about 190 and 130 KB/s). Every word goes
through the 2 KB SRAM bounce buffer with a fault on the VM side, plus paging
of the 2 MB buffers through 256 KB of frames. To SRAM buffers FatFs reaches
about 550–600 KB/s (`fs_test`).

## mmap (mmap_test)

Reading a 1.5 MB file through a read-only mapping, every word once: 3.3 s
(385 pages read from the file, about 470 KB/s including a fault per word).
That's close to FatFs's own `f_read` speed into SRAM, because the pages come
straight from the card into the frames.

Fault-path cost, `vector_test` emulation per fault (fill / verify):

| Build | µs |
|---|---|
| Before FP loads/stores and IT blocks (`7604bcb`) | 3.06 / 3.25 |
| With them (`86ae29e`) | 3.31 / 3.49 |
| With mmap | 3.40 / 3.55 |

The FP support costs about 0.25 µs per fault for every access: the entry
stub reads the faulting instruction to spot FP ones, and the IT state is
checked. mmap adds about 0.07 µs, the check for a mapped file when a page
isn't in RAM and the read-only check on stores.

## llama2.c, stories260K

`run.c` unmodified, `-t 0.0 -n 64`: 0.25 tokens/s, about 4 s per token. The
model has 260K parameters, and every weight access is a fault (the 1 MB of
weights fit in neither the 256 KB of frames nor a cache, and each `float`
load is emulated at about 3.5 µs). The output matches a PC run exactly.

## What would help next

Using the 4 KB numbers:

1. **A cheaper fault path:** emulation is a fixed ~2 s on the fill. Ideas:
   - look up the page once per word instead of once per byte (`vm_load`/`vm_store`);
   - remember the last page used, so repeat hits skip the page-in loop;
   - run the handler and the SD driver from SRAM instead of flash, which
     avoids XIP cache misses.
2. **25 MHz SPI:** reads are now mostly transfer time.
3. **File I/O straight into page frames:** for a whole page of a VM buffer,
   the disk layer could page it in, pin it, and have the SD driver read into
   or write from the frame directly. No fault per word, no bounce copy, so
   `fread` into VM memory would run near SD speed.

## Reproducing

```
make flash FW=vector_test                 # or add PAGE_SIZE=... / P_MEM=...
make monitor
```

The test prints the counters for each phase. Settings passed on the `make`
command line stay in `build/pico` only until the next `make`, which goes back
to the Makefile's defaults.
