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

Pages live in a swap file, `/picovm.swp`, on the card's FAT32 or exFAT
filesystem (ChaN's FatFs), so the rest of the card stays usable for ordinary
files.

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

## Running a program unchanged

Any program with an ordinary `int main(int argc, char **argv)` can run on the
Pico without changes. Add it in `CMakeLists.txt`:

```cmake
add_executable(myprog myprog.c other.c)
picovm_program(myprog MALLOC_IN_VM ARGS "model.bin -n 64 -i \"Once upon a time\"")
```

then `make flash FW=myprog` and `make monitor`. Before `main`, the wrapper
(`src/main/vm_main.c`):
- waits for a terminal on USB serial (`NO_WAIT` to skip);
- sets up the SD card and calls `vm_init`, which mounts the card and opens the
  swap file;
- builds `argv` from `ARGS`, shell style: `"double"` and `'single'` quotes,
  `\` escapes the next character. `argv[0]` is the target's name.

The program can then use:
- `malloc` & co. in virtual memory, with `MALLOC_IN_VM` (C++ `new` always is);
- files: `fopen`, `open`, `mmap`, ...;
- `printf` and `stdin` over USB.

When `main` returns, or on `exit`, `abort` or a failed `assert`:
- open `FILE`s are flushed and files closed, so their data reaches the card;
- `[name exited with status N]` is printed;
- the board idles with USB alive, so `make flash` works without BOOTSEL.

A panic or HardFault reboots the board and the next start prints a crash
report instead of running the program again.

The wrapper works through the linker (`-Wl,--wrap=main`): the SDK's start-up
code calls `__wrap_main`, which calls the program's own `main`. It defines
`panic_handler` and `_exit`, so the program must not. To use other SD pins,
define `void picovm_sd_config(sd_config_t *cfg)`.

### Example: llama2.c

`third_party/llama2c/run.c` is Karpathy's llama2.c inference program,
unmodified. It loads its weights with `mmap` and allocates with `malloc`, and
it runs on the Pico through `picovm_program(llama2c ...)`:

```
make upload FILES="stories260K.bin tok512.bin"   # model files to the card, over USB
make flash FW=llama2c
make monitor
```

The model files are from https://huggingface.co/karpathy/tinyllamas
(`stories260K/`). With `-t 0.0` the output is deterministic and matches
`run.c` on a PC word for word:

```
$ llama2c stories260K.bin -z tok512.bin -t 0.0 -n 64 -s 42 -i "Once upon a time"
Once upon a time, there was a little girl named Lily. She loved to play outside in the park. One day, she saw a big, red ball. She wanted to play with it, but it was too high.
Lily
achieved tok/s: 0.247660
```

About 4 s per token: every weight read is a fault.

### Copying files to the card without a card reader

`make upload FILES="a.bin b.bin"` flashes the `upload` firmware
(`tools/upload.c`) and sends the files to the card's root over USB serial,
checking each with CRC32. `scripts/upload.py` also does `ls`, `rm` and `df`:

```
dev=$(bash scripts/attach.sh)
python3 scripts/upload.py $dev put local.bin /dir/name.bin
python3 scripts/upload.py $dev ls /
```

About 230 KB/s.

## Using the library directly

```c
#include "vm.h"

static sd_card_t card;                       // must outlive the VM
sd_config_t cfg = SD_CONFIG_DEFAULT;
if (sd_init(&card, &cfg) != SD_OK) ...
if (vm_init(&card) != VM_OK) ...             // mounts the card, opens the swap file,
                                             // installs the fault handler, enables the MPU

volatile uint32_t *mem = (volatile uint32_t *)VM_BASE;
mem[1000] = 42;                              // faults, gets paged in, works
```

`vm_init` returns `VM_OK` or one of these errors (`vm_strerror()` gives the text):

| Error | Meaning |
|---|---|
| `VM_ERR_CARD` | card NULL or not initialized |
| `VM_ERR_NO_FS` | no FAT32/exFAT filesystem on the card: format it (PC, or `fs_test`) |
| `VM_ERR_FS` | card or filesystem error while setting up the swap file |
| `VM_ERR_SWAP` | not enough contiguous free space for a `VM_SIZE` swap file |
| `VM_ERR_MPU_IN_USE` | MPU already enabled by someone else, e.g. the SDK's stack guards |
| `VM_ERR_MPU_REGIONS` | MPU has too few regions |

### Swap file

`vm_init` looks for `/picovm.swp` (change with `-DVM_SWAP_FILE=...`). If it is
`VM_SIZE` bytes and in one piece, it's used as is, with no writes. Otherwise
it's emptied and reallocated contiguously with `f_expand`, which only marks
clusters as used in the FAT. Even 1 GB takes well under a second.
Changing `V_MEM` resizes it at the next start.

Once the file exists, FatFs is out of the paging path: `vm_init` notes the
card block where the file starts, and page `n` is read and written directly at
that block + `n × PAGE_SIZE / 512`. FatFs never allocates those clusters to
anything else, so files and the VM share the card safely.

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
vm_stats_get(&st);   // faults, page_reads (map_reads of them from mmap'd files),
                     // zero_fills, evictions, writebacks, discards,
                     // handler_us, sd_read_us, sd_write_us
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
- **Don't touch the swap file** while the VM runs (delete, move, resize), and
  don't write card blocks directly. Files through FatFs are fine.
- **Not persistent:** each `vm_init` starts with an empty address space.
- **Emulated:** all integer loads/stores (`LDR`/`STR` in every size and
  addressing mode, `LDRD`/`STRD`, `LDM`/`STM`), floating-point loads/stores
  (`VLDR`/`VSTR`/`VLDM`/`VSTM`, single and double), including inside IT blocks.
  `LDRT`/`STRT` are emulated as ordinary accesses.
- **Not emulated:** exclusive and atomic loads/stores (`LDREX`/`STREX`,
  `LDA`/`STL`) and loads into PC or SP cause a panic.

### Files (FatFs)

The `fatfs` CMake library is ChaN's FatFs R0.15 on the SD card, with long
file names, exFAT, `f_mkfs`, `f_expand`, fast seek and `f_printf`/`f_gets`
enabled (`drivers/ffconf.h`). `picovm` links it.

With the VM, `vm_init` has already mounted the card unless you did, so just
use the API:

```c
FIL f;
f_open(&f, "/log.txt", FA_WRITE | FA_OPEN_APPEND);
f_printf(&f, "hello\n");
f_close(&f);
```

Without the VM:

```c
static FATFS fs;
sd_diskio_attach(&card);        // after sd_init
f_mount(&fs, "", 1);            // then f_open, f_read, f_write, f_mkdir, ...
```

### C library file functions

`fopen`, `fread`, `fwrite`, `fseek`, `ftell`, `fprintf`, `fgets`, `fclose`, and
the POSIX calls `open`, `read`, `write`, `lseek`, `close`, `stat`, `fstat`,
`mkdir`, `rename`, `remove`/`unlink` work on the card as they do on a PC,
so existing code runs unchanged:

```c
FILE *f = fopen("/model.bin", "rb");
fseek(f, 0, SEEK_END);
long size = ftell(f);
rewind(f);
float *w = malloc(size);        // in virtual memory with picovm_redirect_malloc
fread(w, 1, size, f);
fclose(f);
```

`drivers/fs_posix.c` implements newlib's system calls (`_open`, `_read`, ...)
on FatFs, replacing the SDK's placeholders. It's linked in whenever the card
is attached (`vm_init` or `sd_diskio_attach`), and mounts the card on first
use if nothing has. Paths are FatFs paths: `/dir/file` and `dir/file` both
start at the root (no current directory). File descriptors 0–2 stay the
console. Up to 8 files are open at once (`-DFS_MAX_OPEN=n`). Errors set
`errno` (`ENOENT`, `EEXIST`, `EACCES`, `EMFILE`, `ENOSPC`, `EIO`, ...).

Writes reach the card on `fclose`/`close` (or when FatFs's sector buffer
fills): close files before power-off. `rename` replaces an existing
destination file, like POSIX. FAT has no hard links, so `link` fails.

### mmap

`<sys/mman.h>` maps a file into virtual memory, as on a PC:

```c
int fd = open("/model.bin", O_RDONLY);
struct stat sb;
fstat(fd, &sb);
const float *w = mmap(NULL, sb.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
close(fd);                      // the mapping stays valid
... w[i] ...                    // pages are read from the file on first touch
munmap((void *)w, sb.st_size);
```

`mmap` reserves a page-aligned range in the VM heap and records where the
file's clusters are on the card (fragmented files are fine). A mapped page is
read from the file when first touched, straight through the SD driver. If it's
evicted while clean, it's read again from the file later. Nothing is copied
up front, so mapping a file much bigger than SRAM costs nothing until it's
read.

- `PROT_READ` with `MAP_PRIVATE` or `MAP_SHARED`; a store into such a mapping
  calls `panic_handler()` (a PC would raise `SIGSEGV`).
- `PROT_READ | PROT_WRITE` with `MAP_PRIVATE`: copy-on-write. Changed pages go
  to the swap file and the file itself never changes.
- `MAP_ANONYMOUS` (`fd` -1): zeroed memory.
- `offset` must be a multiple of `PAGE_SIZE`. Past the end of the file, the
  last page reads as zeros.
- Not supported: writable `MAP_SHARED` (`ENOTSUP`: changes wouldn't reach the
  file), `MAP_FIXED`, unmapping part of a mapping. Up to 8 mappings
  (`-DVM_MMAP_MAX=n`).
- Don't change, truncate or delete a file while it's mapped: the mapping
  reads the card blocks it had at `mmap` time.

### FatFs buffers in virtual memory

Buffers, `FIL` and `FATFS` objects may be in virtual memory. The disk layer
copies data for VM addresses through a 2 KB SRAM buffer, because a page fault
in the middle of a card transfer would start the VM's own card command inside
FatFs's. Big transfers to VM buffers are therefore slower than to SRAM.

### Panics

On anything it can't handle, the library calls `panic_handler()`. The default
disables interrupts and loops forever, which also kills USB serial, so the
board then needs BOOTSEL held while replugging before it can be flashed again.
Define your own `panic_handler` (it must not return) to do better.
`examples/test_util.h` has one that saves the details in watchdog scratch
registers and reboots. Several panic sites share one call, so the address it
reports can name the wrong line.

## Configuration

Set on the `make` command line (e.g. `make lib PAGE_SIZE=8192`). The Makefile
passes them to CMake on every build.

| Variable | Default | Meaning |
|---|---|---|
| `PAGE_SIZE` | 4096 | Page size in bytes, a multiple of 512 |
| `V_MEM` | 16777216 (16 MB) | Size of the virtual range and the swap file, a multiple of `PAGE_SIZE`, at most 1073741824 (1 GB); the card needs this much contiguous free space |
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
| `make upload FILES="..."` | Copies files to the SD card's root over USB |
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
- `fs_test` (`examples/fs_test.c`): FatFs on the card, without the VM. Mounts
  it, lists the root, then writes, reads, seeks, expands, renames and deletes
  files in a scratch folder, and leaves `/picovm.txt`. On a card with no
  filesystem it offers to format it (FAT32 up to 32 GB, exFAT above), only
  after you type `F`.
- `args_demo` (`examples/args_demo.c`): an unchanged C program built with
  `picovm_program`. It prints its arguments and the file its previous run
  left (written without `fclose`, so it shows that `exit` flushes), allocates
  1 MB with `malloc`, and exits with status 3.
- `vm_fs_test` (`examples/vm_fs_test.cpp`): the VM and files together. Writes
  a 1 MB file from a buffer in virtual memory and reads it back into another,
  with the `FIL` in virtual memory too, while the VM pages heavily.
- `stdio_test` (`examples/stdio_test.c`): the C library's file functions,
  written as ordinary C with `malloc` redirected to the VM heap: text with
  `fprintf`/`fgets` and append, 2 MB through `fwrite`/`fread` with `ftell` for
  the size, random `fseek`, `r+b` updates, `open`/`read`/`lseek`, `errno` cases,
  `stat`/`mkdir`/`rename`/`remove`.
- `mmap_test` (`examples/mmap_test.c`): `open` + `mmap` of a 1.5 MB file that
  is fragmented on the card (49 pieces): whole file, from an offset, private
  writes that don't reach the file, a `float` array from a mapped file,
  `MAP_ANONYMOUS`, and the error cases.
- `fp_test` (`examples/fp_test.cpp`): floating-point loads/stores in virtual
  memory. All 32 S registers through `VLDM`/`VSTM`, `VLDR`/`VSTR` single and
  double, and `float`/`double` arrays bigger than the page frames.
- `llama2c` (`third_party/llama2c/run.c`): llama2.c, unmodified (see above).
- `upload` (`tools/upload.c`): receives files over USB for `make upload`.
- `sd_test` (`examples/sd_test.c`): SD card smoke test, without the VM. Its
  optional write test (press `w`) overwrites a few blocks in the middle of the
  card and then restores them.
- `picovm_fw` (`main.c`): minimal scratch program (the default `FW`).

`make flash` relies on the firmware's USB serial being alive to reboot it
into BOOTSEL. If the board hangs with interrupts disabled, hold BOOTSEL while
plugging it in, then flash again.

## Layout

```
include/vm.h                  public API
include/vm_malloc_redirect.h  force-included by picovm_redirect_malloc()
include/page.h                internal: frame table, inverted page table
include/swap.h                internal: swap file
src/vm.c                      fault handler, instruction decoder, emulation, MPU setup, vm_init
src/page.c                    frame table, inverted page table, SD page I/O, eviction (clock), discard
src/swap.c                    swap file: find or create it contiguous on the card's filesystem
src/vm_heap.c                 VM heap allocator
src/vm_mmap.c                 mmap/munmap/msync (include/sys/mman.h)
src/vm_new.cpp                C++ operator new/delete
src/main/vm_main.c            main wrapper for picovm_program() (compiled into each program)
src/arch/armv8m/fault_entry.S MemManage entry stub (saves FP registers for VLDR/VSTR/...)
drivers/                      SD card and SPI drivers; sd_diskio.c connects FatFs to the card, ffconf.h configures it,
                              fs_posix.c puts the C library's file calls (fopen, open, ...) on FatFs
third_party/fatfs/            ChaN's FatFs R0.15, unmodified (1-clause BSD-style license)
tools/upload.c                firmware behind `make upload`
scripts/                      flash.ps1, attach.sh (USB to WSL), monitor.sh, upload.py
third_party/llama2c/          llama2.c's run.c (MIT), unmodified
include/picovm_posix.h        POSIX declarations newlib lacks (clock_gettime), force-included by picovm_program
src/vm_time.c                 clock_gettime / clock_getres
examples/                     test firmware (test_util.h: shared start-up, crash report, counters)
docs/performance.md           measurements and tuning
```
