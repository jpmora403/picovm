# picovm

Demand-paged virtual memory for the Raspberry Pi Pico 2 (RP2350, Cortex-M33),
backed by an SD card over SPI. Programs get an address range at `0x60000000`
(16 MB by default, up to 1 GB), far more than the chip's 520 KB of SRAM, and
use it through ordinary pointers, `malloc`, or C++ `new` and STL containers.

The M33 has an MPU, not an MMU, so pages can't be mapped. The virtual range is
left uncovered by the MPU instead: every access to it raises a MemManage
fault, and the handler decodes the faulting load/store, pages the data in from
the card if needed, performs the access on the page's copy in SRAM, and
resumes after the instruction.

## Hardware

- Raspberry Pi Pico 2 / Pico 2 W (RP2350). It doesn't work on the RP2040
  (original Pico/Pico W): the M0+ has no MemManage fault, no fault address
  register and an older MPU. When flashing, an RP2040's BOOTSEL drive shows up
  as `RPI-RP2` and silently ignores the image; a Pico 2's shows up as `RP2350`.
- micro SD breakout on `spi0` (`SD_CONFIG_DEFAULT` in `drivers/sd.h`):

  | Breakout | Pico 2 pin |
  |---|---|
  | MISO | GP16 (pin 21) |
  | CS | GP17 (pin 22) |
  | SCK | GP18 (pin 24) |
  | MOSI | GP19 (pin 25) |
  | VCC | VBUS, 5V (pin 40): the breakout has its own regulator, and on 3V3 the card times out during init |
  | GND | any GND |

## Using it

```c
#include "vm.h"

static sd_card_t card;                       // must outlive the VM
sd_config_t cfg = SD_CONFIG_DEFAULT;
if (sd_init(&card, &cfg) != SD_OK) ...
if (vm_init(&card) != VM_OK) ...             // installs the fault handler, enables the MPU

volatile uint32_t *mem = (volatile uint32_t *)VM_BASE;
mem[1000] = 42;                              // faults, gets paged in, works
```

`vm_init` returns `VM_OK`, `VM_ERR_CARD` (card NULL or not initialized),
`VM_ERR_CARD_SIZE` (card smaller than `VM_SIZE`), `VM_ERR_MPU_IN_USE` (MPU
already enabled by someone else, e.g. the SDK's stack guards) or
`VM_ERR_MPU_REGIONS`.

### Heap

`vm_malloc`, `vm_calloc`, `vm_realloc` and `vm_free` allocate from the virtual
range. Before `vm_init` succeeds they fall back to the normal SRAM heap.
`vm_free`/`vm_realloc` accept pointers from either heap: anything outside the
virtual range is passed to the real `free`/`realloc`.

**C++:** `operator new`/`delete` (all forms) use the VM heap automatically, so
a plain `std::vector<int>` lives in virtual memory. The SDK's own
`new`/`delete` are disabled for this (`PICO_CXX_DISABLE_ALLOCATION_OVERRIDES=1`,
set by the library).

**C:** existing code doesn't need to change. List its files in CMake:

```cmake
picovm_redirect_malloc(main.c old_code.c)
```

That force-includes `include/vm_malloc_redirect.h` into just those files,
mapping `malloc`/`calloc`/`realloc`/`free` to the `vm_` versions. The SDK's
files keep using the fast SRAM heap. A struct member named `malloc` or `free`
in a redirected file causes a compile error; leave that file out.

The allocator keeps all of its bookkeeping in SRAM, so `vm_malloc`/`vm_free`
themselves never fault. The virtual range is split in two:

- **Small region:** allocations up to 1 KB, in 64-byte chunks. Half of
  `V_MEM` up to 16 MB, 8 MB above that.
- **Large region:** everything bigger, in 4 KB chunks, page-aligned.

If one region is full, an allocation tries the other. Each region tracks its
chunks with two bitmaps (2 bits per chunk): about 33 KB at 16 MB, about 95 KB
at 1 GB. The split is tunable with `-DVM_HEAP_CHUNK`, `-DVM_HEAP_LARGE_CHUNK`,
`-DVM_HEAP_SMALL_MAX` and `-DVM_HEAP_SMALL_REGION` (see `src/vm_heap.c`).

`vm_free` drops the pages that lay entirely inside the freed block: they're
never written back to the card, and their next use starts as zeros instead of
an SD read. Pages the block only partly covered are kept.

### Counters

```c
vm_stats_t st;
vm_stats_get(&st);   // faults, page_reads, zero_fills, evictions, writebacks,
                     // discards, handler_us, sd_read_us, sd_write_us
vm_stats_reset();
```

`vm_init` resets them. `print_stats()` in `examples/test_util.h` shows how to
print a breakdown.

### Limits

- **Every access faults**, even to a page already in RAM. Expect about
  2.6–3 µs per access before any SD traffic (see `docs/performance.md`).
- **No DMA or other hardware** on VM memory: DMA, USB and PIO bypass the MPU and
  get a bus error at `0x6xxxxxxx`.
- **No VM access with interrupts disabled** (for example inside
  `save_and_disable_interrupts()`): MemManage can't run then, and the access
  becomes a HardFault.
- **Thread mode only:** the handler rejects faults from interrupt handlers.
- **One core:** only the core that called `vm_init` (the MPU is per core).
- **The SD card belongs to the VM** after `vm_init`: don't use it, or its SPI
  bus, yourself.
- **Not persistent:** each `vm_init` starts with an empty address space.
- **Not emulated:** exclusive and atomic loads/stores (`LDREX`/`STREX`,
  `LDA`/`STL`), loads into PC or SP, and VM accesses inside an IT block cause a
  panic. `LDRT`/`STRT` are emulated as ordinary accesses.

### Panics

On anything it can't handle, the library calls `panic_handler()`. The default
disables interrupts and loops forever, which also kills USB serial, so the
board then needs BOOTSEL held while replugging before it can be flashed again.
Define your own `panic_handler` (it must not return) to do better.
`vector_test.cpp` has one that saves the details in watchdog scratch registers
and reboots.

## Configuration

Set on the `make` command line (e.g. `make lib PAGE_SIZE=8192`). The Makefile
passes them to CMake on every build.

| Variable | Default | Meaning |
|---|---|---|
| `PAGE_SIZE` | 4096 | Page size in bytes, a multiple of 512 |
| `V_MEM` | 16777216 (16 MB) | Size of the virtual range, a multiple of `PAGE_SIZE`, at most 1073741824 (1 GB); the card must be at least this big |
| `P_MEM` | 262144 (256 KB) | SRAM for page frames (`P_MEM / PAGE_SIZE` frames, at least 2) |

SRAM used by the library at the defaults: 256 KB of frames, 33 KB of heap
bitmaps, and a 256-byte inverted page table (its size depends on the number of
frames, not on `V_MEM`). At `V_MEM=1073741824` (1 GB): the same frames, 95 KB of
heap bitmaps and 32 KB for the `written` bits, about 383 KB in total.
`docs/performance.md` explains how these were chosen.

The 1 GB limit is the free address window the MPU leaves for the VM
(`0x60000000–0x9FFFFFFF`).

## Building and running

| Command | Does |
|---|---|
| `make lib` | Builds the library (`build/pico/libpicovm.a`) through CMake and the Pico SDK |
| `make firmware FW=name` | Builds only that firmware image |
| `make flash FW=name` | Builds it and flashes it, rebooting the board into BOOTSEL over USB first |
| `make monitor` | Attaches the Pico's USB serial to WSL and opens picocom (exit with Ctrl-A Ctrl-X) |
| `make clean` | Removes build outputs, keeps CMake's configuration |
| `make distclean` | Also removes `build/pico` |

Firmware images:

- `vector_test` (`examples/vector_test.cpp`): fills a `std::vector<uint32_t>` to
  1 MB, about twice the SRAM, verifies every element, and prints timings and
  counters for each phase. If it crashes, it saves a report and reboots; the
  next start prints the report instead of running the test.
- `gb_test` (`examples/gb_test.cpp`): exercises a 1 GB range without filling it.
  It allocates the whole range, writes and checks one word per megabyte and the
  last word, makes and frees 6000 small objects, and allocates the largest
  single block. About 45 s. Build with `make flash FW=gb_test V_MEM=1073741824`.
- `sd_test` (`examples/sd_test.c`): SD card smoke test, without the VM.
- `picovm_fw` (`main.c`): minimal scratch program (the default `FW`).

`make flash` relies on the firmware's USB serial being alive to reboot it
into BOOTSEL. If the board hangs with interrupts disabled, hold BOOTSEL while
plugging it in, then flash again.

## Layout

```
include/vm.h                  public API
include/vm_malloc_redirect.h  force-included by picovm_redirect_malloc()
include/page.h                internal: frame table, inverted page table
src/vm.c                      fault handler, instruction decoder, emulation, MPU setup, vm_init
src/page.c                    frame table, inverted page table, SD page I/O, eviction (clock), discard
src/vm_heap.c                 VM heap allocator
src/vm_new.cpp                C++ operator new/delete
src/arch/armv8m/fault_entry.S MemManage entry stub
drivers/                      SD card and SPI drivers
examples/                     test firmware (test_util.h: shared start-up, crash report, counters)
docs/performance.md           measurements and tuning
```
