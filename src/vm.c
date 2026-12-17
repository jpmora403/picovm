#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "vm.h"
#include "page.h"
#include "swap.h"
#include "vm_mmap.h"
#include "hardware/exception.h"
#include "hardware/sync.h"
#include "hardware/timer.h"

#define SHCSR  (*(volatile uint32_t *)0xE000ED24)
#define CFSR   (*(volatile uint32_t *)0xE000ED28)
#define MMFAR  (*(volatile uint32_t *)0xE000ED34)

// ARMv8-M MPU (the calling core's; Secure view when running Secure)
#define MPU_TYPE   (*(volatile uint32_t *)0xE000ED90)
#define MPU_CTRL   (*(volatile uint32_t *)0xE000ED94)
#define MPU_RNR    (*(volatile uint32_t *)0xE000ED98)
#define MPU_RBAR   (*(volatile uint32_t *)0xE000ED9C)
#define MPU_RLAR   (*(volatile uint32_t *)0xE000EDA0)
#define MPU_MAIR0  (*(volatile uint32_t *)0xE000EDC0)
#define MPU_MAIR1  (*(volatile uint32_t *)0xE000EDC4)

#define SHCSR_MEMFAULTENA (1u << 16)
#define MPU_CTRL_ENABLE   (1u << 0)

#define CFSR_DACCVIOL   (1u << 1)
#define CFSR_MMARVALID  (1u << 7)
#define CFSR_MMFSR_MASK 0xFFu        // MemManage status bits, write 1 to clear

#define EXC_RETURN_MODE  (1u << 3)   // 1 = fault came from thread mode
#define EXC_RETURN_FTYPE (1u << 4)   // 0 = extended (FP) frame
#define XPSR_ALIGN_PAD   (1u << 9)   // 1 = 4 bytes of padding above the frame
#define XPSR_IT_MASK     ((0x3Fu << 10) | (0x3u << 25))  // IT/ICI bits

// Everything the decoders need to read the faulting code's registers.
typedef struct {
    uint32_t *hw;          // hardware-stacked frame
    uint32_t *saved;       // stub-pushed r3-r11, EXC_RETURN
    uint32_t  exc_return;
    uint32_t *fpsave;      // FP load/store only: stub-saved FP registers
                           // (s16-s31 with an extended frame, else s0-s31)
} fault_ctx_t;

// One decoded load/store. Every decoder fills this in; vm_execute() carries
// it out, so the paging, transfer, writeback and PC logic exists only once.
typedef struct {
    uint8_t  len;        // instruction length in bytes: 2 or 4
    bool     load;       // true = load, false = store
    uint8_t  size;       // bytes per register: 1, 2 or 4
    bool     sign_ext;   // LDRSB / LDRSH
    uint16_t reglist;    // bit n set = register n is transferred, lowest
                         // register at the lowest address (single LDR/STR:
                         // just 1u << Rt)
    bool     dual;       // LDRD/STRD: transfer rt[0] then rt[1] instead of
    uint8_t  rt[2];      // reglist (they need not be in ascending order)
    uint32_t addr;       // first byte accessed
    bool     writeback;  // write new_base to rn after the transfer
    uint8_t  rn;         // base register
    uint32_t new_base;
    bool     fp;         // VLDR/VSTR/VLDM/VSTM: transfer fp_count words to or
    uint8_t  fp_first;   // from s[fp_first], s[fp_first + 1], ... (a double
    uint8_t  fp_count;   // register Dn is s[2n] at the lower address, s[2n+1])
} mem_op_t;

/*
 * vm_fault_handler(uint32_t *hw, uint32_t *saved, uint32_t exc_return, uint32_t *fpsave)
 *
 * Stack layout at entry (stack grows DOWN; higher addresses at top).
 *
 *   hw: pushed by HARDWARE on fault entry
 *       on MSP or PSP (EXC_RETURN bit 2: 0 = MSP, 1 = PSP)
 *
 *          +------------------------+
 *          | (FP regs S0-S15, FPSCR,|  only if EXC_RETURN bit 4 == 0
 *          |  reserved: 18 words)   |
 *          | (4 bytes padding)      |  only if hw[7] (xPSR) bit 9 == 1
 *          +------------------------+
 *   hw[7]  | xPSR                   |  +0x1C  flags, IT state, bit 9 = padding
 *   hw[6]  | PC                     |  +0x18  addr of FAULTING instruction -> advance it
 *   hw[5]  | LR                     |  +0x14  faulting code's LR
 *   hw[4]  | R12                    |  +0x10
 *   hw[3]  | R3                     |  +0x0C
 *   hw[2]  | R2                     |  +0x08
 *   hw[1]  | R1                     |  +0x04
 *   hw[0]  | R0                     |  +0x00  <- hw
 *          +------------------------+
 *
 *   saved: pushed by isr_memmanage stub (push {r3-r11, lr})
 *          always on MSP
 *
 *          +------------------------+
 *   s[9]   | EXC_RETURN             |  +0x24  DO NOT MODIFY (needed for bx lr)
 *   s[8]   | R11                    |  +0x20
 *   s[7]   | R10                    |  +0x1C
 *   s[6]   | R9                     |  +0x18
 *   s[5]   | R8                     |  +0x14
 *   s[4]   | R7                     |  +0x10
 *   s[3]   | R6                     |  +0x0C
 *   s[2]   | R5                     |  +0x08
 *   s[1]   | R4                     |  +0x04
 *   s[0]   | R3 (filler)            |  +0x00  <- saved   IGNORE: real R3 is hw[3]
 *          +------------------------+
 *          | vm_fault_handler locals|  (MSP continues downward)
 *
 * Register number -> location:
 *   r0-r3  -> hw[n]
 *   r4-r11 -> saved[n - 3]
 *   r12    -> hw[4]
 *   r13 sp -> not stored: (uint32_t)hw + 32
 *                         + 72 if EXC_RETURN bit 4 == 0 (FP frame)
 *                         + 4  if hw[7] bit 9 == 1      (padding)
 *   r14 lr -> hw[5]
 *   r15 pc -> hw[6]
 *
 * EXC_RETURN bits:
 *   bit 2: frame stack     (0 = MSP, 1 = PSP)
 *   bit 3: faulting mode   (0 = handler/ISR, 1 = thread)
 *   bit 4: frame type      (0 = extended FP frame, 1 = basic frame)
 *
 * Rules:
 *   - Writes to hw[0..7] take effect on exception return (hardware pop).
 *   - Writes to saved[1..8] take effect on the stub's pop.
 *   - Pointers are only valid during this call; never store them.
 *   - Bare-metal Pico: hw and saved are both on MSP, saved directly below hw.
 *     With an RTOS, hw may be on a task's PSP while saved is on MSP.
 */

// ---------------------------------------------------------------------------
// Register access (see the table above)
// ---------------------------------------------------------------------------

// Value of register n as the faulting instruction sees it. r15 reads as the
// instruction's address + 4 (Thumb); PC-relative decoders also align it down
// to a word (see pc_base).
static uint32_t reg_read(const fault_ctx_t *ctx, unsigned n) {
    if (n <= 3)  return ctx->hw[n];
    if (n <= 11) return ctx->saved[n - 3];
    switch (n) {
    case 12: return ctx->hw[4];
    case 13: {
        uint32_t sp = (uint32_t)ctx->hw + 32;
        if (!(ctx->exc_return & EXC_RETURN_FTYPE)) sp += 72;
        if (ctx->hw[7] & XPSR_ALIGN_PAD)            sp += 4;
        return sp;
    }
    case 14: return ctx->hw[5];
    default: return ctx->hw[6] + 4;
    }
}

// Write register n; takes effect when the handler returns. SP and PC are not
// writable here: moving SP would mean moving the stacked frame, and loading
// PC needs interworking. vm_execute() rejects ops that would need either.
static void reg_write(const fault_ctx_t *ctx, unsigned n, uint32_t value) {
    if (n <= 3)       ctx->hw[n] = value;
    else if (n <= 11) ctx->saved[n - 3] = value;
    else if (n == 12) ctx->hw[4] = value;
    else if (n == 14) ctx->hw[5] = value;
    else              panic_handler();
}

// Base for PC-relative (literal) addressing: Align(PC, 4)
static uint32_t pc_base(const fault_ctx_t *ctx) {
    return reg_read(ctx, 15) & ~3u;
}

// Floating-point register Sn (n < 32), in its saved copy: the stub restores
// it from there on return (see fault_entry.S)
static uint32_t *fp_reg(const fault_ctx_t *ctx, unsigned n) {
    if (!(ctx->exc_return & EXC_RETURN_FTYPE))      // extended frame
        return n < 16 ? &ctx->hw[8 + n] : &ctx->fpsave[n - 16];
    return &ctx->fpsave[n];
}

// ---------------------------------------------------------------------------
// Decoders: fill in *op from the instruction; return false if the encoding is
// not a load/store they handle. vm_decode() has already zeroed *op and set
// len. Each decoder sets load, size, sign_ext, reglist (or dual/rt), addr,
// and writeback/rn/new_base if the instruction updates its base register.
//
// Bit layouts are from the ARMv8-M Architecture Reference Manual, T32
// instruction set encoding.
// ---------------------------------------------------------------------------

// LDR (literal) T1: 01001 Rt:3 imm8
static bool decode_ld_literal_pool(uint16_t insn, const fault_ctx_t *ctx, mem_op_t *op) {
    unsigned rt   = (insn >> 8) & 7;
    unsigned imm8 = insn & 0xFF;

    op->load    = true;
    op->size    = 4;
    op->reglist = 1u << rt;
    op->addr    = pc_base(ctx) + (imm8 << 2);
    return true;
}

// Load/store (register offset): 0101 opB:3 Rm:3 Rn:3 Rt:3
static bool decode_ld_st_single_registerOff(uint16_t insn, const fault_ctx_t *ctx, mem_op_t *op) {
    // opB -> {load, size, sign_ext}
    static const struct { bool load; uint8_t size; bool sign_ext; } kinds[8] = {
        { false, 4, false },  // 000 STR
        { false, 2, false },  // 001 STRH
        { false, 1, false },  // 010 STRB
        { true,  1, true  },  // 011 LDRSB
        { true,  4, false },  // 100 LDR
        { true,  2, false },  // 101 LDRH
        { true,  1, false },  // 110 LDRB
        { true,  2, true  },  // 111 LDRSH
    };
    unsigned opB = (insn >> 9) & 7;
    unsigned rm  = (insn >> 6) & 7;
    unsigned rn  = (insn >> 3) & 7;
    unsigned rt  = insn & 7;

    op->load     = kinds[opB].load;
    op->size     = kinds[opB].size;
    op->sign_ext = kinds[opB].sign_ext;
    op->reglist  = 1u << rt;
    op->addr     = reg_read(ctx, rn) + reg_read(ctx, rm);
    return true;
}

// STR/LDR/STRB/LDRB (immediate) T1: 011 B L imm5 Rn:3 Rt:3
static bool decode_ld_st_single_wordOrByte(uint16_t insn, const fault_ctx_t *ctx, mem_op_t *op) {
    bool     byte = (insn >> 12) & 1;
    unsigned imm5 = (insn >> 6) & 0x1F;
    unsigned rn   = (insn >> 3) & 7;
    unsigned rt   = insn & 7;

    op->load    = (insn >> 11) & 1;
    op->size    = byte ? 1 : 4;
    op->reglist = 1u << rt;
    op->addr    = reg_read(ctx, rn) + imm5 * op->size;   // imm5 is scaled by size
    return true;
}

// Two groups share the 100x prefix:
//   STRH/LDRH (immediate) T1:   1000 L imm5 Rn:3 Rt:3
//   STR/LDR (SP-relative) T2:   1001 L Rt:3 imm8
static bool decode_ld_st_halfW(uint16_t insn, const fault_ctx_t *ctx, mem_op_t *op) {
    op->load = (insn >> 11) & 1;

    if (insn & (1u << 12)) {   // SP-relative word
        unsigned rt   = (insn >> 8) & 7;
        unsigned imm8 = insn & 0xFF;
        op->size    = 4;
        op->reglist = 1u << rt;
        op->addr    = reg_read(ctx, 13) + (imm8 << 2);
    } else {                   // halfword
        unsigned imm5 = (insn >> 6) & 0x1F;
        unsigned rn   = (insn >> 3) & 7;
        unsigned rt   = insn & 7;
        op->size    = 2;
        op->reglist = 1u << rt;
        op->addr    = reg_read(ctx, rn) + (imm5 << 1);
    }
    return true;
}

// STM (STMIA) T1: 11000 Rn:3 reglist:8. Always writes back.
static bool decode_st_multiple(uint16_t insn, const fault_ctx_t *ctx, mem_op_t *op) {
    unsigned rn   = (insn >> 8) & 7;
    uint16_t list = insn & 0xFF;
    if (list == 0)
        return false;          // UNPREDICTABLE

    op->load      = false;
    op->size      = 4;
    op->reglist   = list;
    op->addr      = reg_read(ctx, rn);
    op->writeback = true;
    op->rn        = rn;
    op->new_base  = op->addr + 4u * __builtin_popcount(list);
    return true;
}

// LDM (LDMIA) T1: 11001 Rn:3 reglist:8. Writes back only if Rn is not in
// the list (if it is, the loaded value wins).
static bool decode_ld_multiple(uint16_t insn, const fault_ctx_t *ctx, mem_op_t *op) {
    unsigned rn   = (insn >> 8) & 7;
    uint16_t list = insn & 0xFF;
    if (list == 0)
        return false;          // UNPREDICTABLE

    op->load      = true;
    op->size      = 4;
    op->reglist   = list;
    op->addr      = reg_read(ctx, rn);
    op->writeback = !(list & (1u << rn));
    op->rn        = rn;
    op->new_base  = op->addr + 4u * __builtin_popcount(list);
    return true;
}

// LDM/STM (IA and DB), 32-bit:
//   hw1: 1110 100 op:2 0 W L Rn:4     op 01 = IA, 10 = DB
//   hw2: P M 0 reglist:13             (P, M = PC, LR)
static bool decode_32_multiple(uint16_t hw1, uint16_t hw2, const fault_ctx_t *ctx, mem_op_t *op) {
    unsigned mode = (hw1 >> 7) & 3;
    bool     w    = (hw1 >> 5) & 1;
    bool     load = (hw1 >> 4) & 1;
    unsigned rn   = hw1 & 0xF;
    uint16_t list = hw2;

    if (mode != 1 && mode != 2)              // 00 / 11: other instructions
        return false;
    if (rn == 15 || __builtin_popcount(list) < 2 || (list & (1u << 13)))
        return false;                        // UNPREDICTABLE
    if (!load && (list & (1u << 15)))
        return false;                        // STM can't store PC

    uint32_t base  = reg_read(ctx, rn);
    uint32_t bytes = 4u * __builtin_popcount(list);

    op->load      = load;
    op->size      = 4;
    op->reglist   = list;
    op->addr      = (mode == 1) ? base : base - bytes;
    op->writeback = w && !(load && (list & (1u << rn)));
    op->rn        = rn;
    op->new_base  = (mode == 1) ? base + bytes : base - bytes;
    return true;
}

// LDRD/STRD (immediate and literal):
//   hw1: 1110 100 P U 1 W L Rn:4
//   hw2: Rt:4 Rt2:4 imm8
// P == 0 && W == 0 is the exclusive/table-branch group instead.
static bool decode_32_dual(uint16_t hw1, uint16_t hw2, const fault_ctx_t *ctx, mem_op_t *op) {
    bool     p    = (hw1 >> 8) & 1;
    bool     u    = (hw1 >> 7) & 1;
    bool     w    = (hw1 >> 5) & 1;
    bool     load = (hw1 >> 4) & 1;
    unsigned rn   = hw1 & 0xF;
    unsigned rt   = (hw2 >> 12) & 0xF;
    unsigned rt2  = (hw2 >> 8) & 0xF;
    uint32_t off  = (hw2 & 0xFF) << 2;

    if (!p && !w)
        return false;                        // LDREX/STREX/TBB/... not handled
    if (rn == 15 && (!load || w))
        return false;                        // literal form is load-only, no writeback

    uint32_t base   = (rn == 15) ? pc_base(ctx) : reg_read(ctx, rn);
    uint32_t offset = u ? base + off : base - off;

    op->load      = load;
    op->size      = 4;
    op->dual      = true;
    op->rt[0]     = rt;
    op->rt[1]     = rt2;
    op->addr      = p ? offset : base;
    op->writeback = w;
    op->rn        = rn;
    op->new_base  = offset;
    return true;
}

// Single-register loads/stores, 32-bit:
//   hw1: 1111 100 S A size:2 L Rn:4
//     S = sign-extend (LDRSB/LDRSH), size 00 byte, 01 half, 10 word
//   A == 1:               hw2: Rt:4 imm12                 Rn + imm12
//   A == 0, hw2[11] == 1: hw2: Rt:4 1 P U W imm8          pre/post-index, +/-imm8
//   A == 0, hw2[11:6]==0: hw2: Rt:4 000000 imm2 Rm:4      Rn + (Rm << imm2)
//   Rn == 15 (loads):     A is U instead;                 Align(PC,4) +/- imm12
static bool decode_32_single(uint16_t hw1, uint16_t hw2, const fault_ctx_t *ctx, mem_op_t *op) {
    bool     s    = (hw1 >> 8) & 1;
    bool     a    = (hw1 >> 7) & 1;
    unsigned sz   = (hw1 >> 5) & 3;
    bool     load = (hw1 >> 4) & 1;
    unsigned rn   = hw1 & 0xF;
    unsigned rt   = (hw2 >> 12) & 0xF;

    if (sz == 3 || (s && (!load || sz == 2)))
        return false;                        // not a load/store encoding
    if (load && rt == 15 && sz != 2)
        return false;                        // PLD/PLI hints: these don't fault

    op->load     = load;
    op->size     = 1u << sz;
    op->sign_ext = s;
    op->reglist  = 1u << rt;

    if (rn == 15) {                          // literal
        if (!load)
            return false;
        uint32_t imm12 = hw2 & 0xFFF;
        op->addr = a ? pc_base(ctx) + imm12 : pc_base(ctx) - imm12;
        return true;
    }

    uint32_t base = reg_read(ctx, rn);

    if (a) {                                 // positive imm12
        op->addr = base + (hw2 & 0xFFF);
    } else if (hw2 & (1u << 11)) {           // imm8, P U W
        bool     p    = (hw2 >> 10) & 1;
        bool     u    = (hw2 >> 9) & 1;
        bool     w    = (hw2 >> 8) & 1;
        uint32_t imm8 = hw2 & 0xFF;
        if (!p && !w)
            return false;                    // UNDEFINED
        // P=1 U=1 W=0 is LDRT/STRT (unprivileged); treated as a plain access
        uint32_t offset = u ? base + imm8 : base - imm8;
        op->addr      = p ? offset : base;
        op->writeback = w;
        op->rn        = rn;
        op->new_base  = offset;
    } else if (((hw2 >> 6) & 0x3F) == 0) {   // register offset
        unsigned rm   = hw2 & 0xF;
        unsigned imm2 = (hw2 >> 4) & 3;
        if (rm == 13 || rm == 15)
            return false;                    // UNPREDICTABLE
        op->addr = base + (reg_read(ctx, rm) << imm2);
    } else {
        return false;
    }
    return true;
}

// Floating-point loads/stores (FPv5: single and double precision):
//   hw1: 1110 110 P U D W L Rn:4
//   hw2: Vd:4 101 sz imm8:8          sz: 0 = single (Sd = Vd:D), 1 = double (Dd = D:Vd)
//   P=1 W=0: VLDR/VSTR, address Rn +/- imm8*4 (Rn = PC: Align(PC, 4))
//   P=0 U=1: VLDM/VSTM increment after, W = writeback
//   P=1 U=0 W=1: VLDM/VSTM decrement before, with writeback (VPUSH/VPOP)
//   imm8 = number of words for the multiple forms.
static bool decode_32_fp(uint16_t hw1, uint16_t hw2, const fault_ctx_t *ctx, mem_op_t *op) {
    bool     p    = (hw1 >> 8) & 1;
    bool     u    = (hw1 >> 7) & 1;
    unsigned d    = (hw1 >> 6) & 1;
    bool     w    = (hw1 >> 5) & 1;
    bool     load = (hw1 >> 4) & 1;
    unsigned rn   = hw1 & 0xF;
    unsigned vd   = (hw2 >> 12) & 0xF;
    bool     dbl  = (hw2 >> 8) & 1;
    uint32_t imm8 = hw2 & 0xFF;

    op->fp       = true;
    op->load     = load;
    op->size     = 4;
    op->fp_first = dbl ? 2 * (d << 4 | vd) : (vd << 1 | d);

    if (p && !w) {                                   // VLDR / VSTR
        uint32_t base = (rn == 15) ? pc_base(ctx) : reg_read(ctx, rn);
        op->addr     = u ? base + imm8 * 4 : base - imm8 * 4;
        op->fp_count = dbl ? 2 : 1;
    } else if ((!p && u) || (p && !u && w)) {        // VLDM / VSTM
        if (rn == 15)
            return false;
        uint32_t base  = reg_read(ctx, rn);
        op->fp_count  = dbl ? (imm8 & ~1u) : imm8;   // odd imm8 with D regs: FLDMX/FSTMX
        op->addr      = u ? base : base - imm8 * 4;
        op->writeback = w;
        op->rn        = rn;
        op->new_base  = u ? base + imm8 * 4 : base - imm8 * 4;
    } else {
        return false;                                // VMOV to/from two core registers, or undefined
    }
    return op->fp_count != 0 && op->fp_first + op->fp_count <= 32;
}

// 32-bit loads and stores
static bool decode_32bit(uint16_t hw1, uint16_t hw2, const fault_ctx_t *ctx, mem_op_t *op) {
    if ((hw1 & 0xFE40) == 0xE800) return decode_32_multiple(hw1, hw2, ctx, op);  // 1110 100x x0xx
    if ((hw1 & 0xFE40) == 0xE840) return decode_32_dual(hw1, hw2, ctx, op);      // 1110 100x x1xx
    if ((hw1 & 0xFE00) == 0xF800) return decode_32_single(hw1, hw2, ctx, op);    // 1111 100x xxxx
    if ((hw1 & 0xFE00) == 0xEC00 && ((hw2 >> 9) & 7) == 5)                       // 1110 110x, coprocessor 10/11
        return ctx->fpsave ? decode_32_fp(hw1, hw2, ctx, op) : false;
    return false;
}

// Decode the instruction at the faulting PC. Returns false if it isn't a
// load or store the VM handles.
static bool vm_decode(const fault_ctx_t *ctx, mem_op_t *op) {
    const uint16_t *pc = (const uint16_t *)ctx->hw[6];
    uint16_t hw1 = pc[0];

    *op = (mem_op_t){0};

    if ((hw1 >> 11) >= 0x1D) {   // 0b11101, 0b11110, 0b11111: 32-bit
        op->len = 4;
        return decode_32bit(hw1, pc[1], ctx, op);
    }

    op->len = 2;
    if ((hw1 & 0xF800) == 0x4800) return decode_ld_literal_pool(hw1, ctx, op);
    if ((hw1 & 0xF000) == 0x5000) return decode_ld_st_single_registerOff(hw1, ctx, op);
    if ((hw1 & 0xE000) == 0x6000) return decode_ld_st_single_wordOrByte(hw1, ctx, op);
    if ((hw1 & 0xE000) == 0x8000) return decode_ld_st_halfW(hw1, ctx, op);
    if ((hw1 & 0xF800) == 0xC000) return decode_st_multiple(hw1, ctx, op);
    if ((hw1 & 0xF800) == 0xC800) return decode_ld_multiple(hw1, ctx, op);
    return false;
}

// ---------------------------------------------------------------------------
// Execution
// ---------------------------------------------------------------------------

// Physical address of virtual byte vaddr. Its page must already be resident.
// Marks the frame accessed, and dirty if this is a write.
static uint8_t *vm_translate(uint32_t vaddr, bool write) {
    uint32_t vpage = (vaddr - VM_BASE) / PAGE_SIZE;
    if (vpage >= PAGES)
        panic_handler();                     // outside the virtual region

    uint16_t f = page_lookup(vpage);
    if (f == NO_FRAME)
        panic_handler();                     // vm_page_in_range() missed it

    frameTable[f].accessed = true;
    if (write)
        frameTable[f].dirty = true;
    return &frames[f][(vaddr - VM_BASE) % PAGE_SIZE];
}

// Make every page overlapping [addr, addr + span) resident, and pin each one
// so that loading one page can't evict another. vm_unpin_range() releases
// them once the transfer is done. An access spans at most 2 pages (largest is
// a 64-byte LDM/STM; PAGE_SIZE >= 512).
static void vm_page_in_range(uint32_t addr, uint32_t span) {
    uint32_t first = (addr - VM_BASE) / PAGE_SIZE;
    uint32_t last  = (addr + span - 1 - VM_BASE) / PAGE_SIZE;
    if (first >= PAGES || last >= PAGES)
        panic_handler();               // access not entirely in the virtual region

    for (uint32_t vp = first; vp <= last; vp++) {
        uint16_t f = page_lookup(vp);

        if (f == NO_FRAME) {
            // Find an empty frame, or evict one
            for (uint16_t i = 0; i < NFRAMES; i++)
                if (!frameTable[i].valid) { f = i; break; }
            if (f == NO_FRAME)
                f = find_swap();

            // Fill it: from the card if this page was ever written, else zeros
            if (written[vp / 8] & (1u << (vp % 8)))
                page_read(vp, frames[f]);
            else if (mmap_fill_page(vp, frames[f]))
                ;                      // mapped file: from the file (or zeros past its end)
            else {
                memset(frames[f], 0, PAGE_SIZE);
                vm_stats.zero_fills++;
            }

            page_map(vp, f);           // clean, not accessed
        }

        frameTable[f].pinned = true;   // resident or just loaded: pin either way
    }
}

// Release the pins taken by vm_page_in_range() for the same range. The pages
// are still resident, so page_lookup() still finds their frames.
static void vm_unpin_range(uint32_t addr, uint32_t span) {
    uint32_t first = (addr - VM_BASE) / PAGE_SIZE;
    uint32_t last  = (addr + span - 1 - VM_BASE) / PAGE_SIZE;

    for (uint32_t vp = first; vp <= last; vp++)
        frameTable[page_lookup(vp)].pinned = false;
}

// Byte-by-byte, so an access that crosses a page boundary still works.
// Little-endian, like the core.
static uint32_t vm_load(uint32_t vaddr, unsigned size) {
    uint32_t v = 0;
    for (unsigned i = 0; i < size; i++)
        v |= (uint32_t)*vm_translate(vaddr + i, false) << (8 * i);
    return v;
}

static void vm_store(uint32_t vaddr, uint32_t v, unsigned size) {
    for (unsigned i = 0; i < size; i++)
        *vm_translate(vaddr + i, true) = (uint8_t)(v >> (8 * i));
}

// IT block state, from xPSR: IT[7:2] in bits 15:10, IT[1:0] in bits 26:25.
// The same bits hold ICI (an interrupted LDM/STM) when IT[3:0] is 0.
static uint32_t it_state(uint32_t xpsr) {
    return ((xpsr >> 10) & 0x3F) << 2 | ((xpsr >> 25) & 3);
}

// Is the faulting instruction resumable by emulation? Not if xPSR holds ICI
// state (a partly done LDM/STM: we'd redo it from the start, and the bits
// would be wrong afterwards).
static bool ici_pending(const fault_ctx_t *ctx) {
    uint32_t it = it_state(ctx->hw[7]);
    return it != 0 && (it & 0xF) == 0;
}

// Resume after the emulated instruction. Inside an IT block, also advance
// the IT state as the core would (ITAdvance). The instruction's condition
// passed: one that fails doesn't access memory, so it can't fault.
static void advance_pc(const fault_ctx_t *ctx, unsigned len) {
    ctx->hw[6] += len;
    uint32_t it = it_state(ctx->hw[7]);
    if (it == 0)
        return;
    it = (it & 7) == 0 ? 0 : (it & 0xE0) | ((it << 1) & 0x1F);
    ctx->hw[7] = (ctx->hw[7] & ~XPSR_IT_MASK) | ((it >> 2) & 0x3F) << 10 | (it & 3) << 25;
}

// Carry out a decoded load/store as if the faulting instruction had run.
static void vm_execute_fp(const fault_ctx_t *ctx, const mem_op_t *op);

static void vm_execute(const fault_ctx_t *ctx, const mem_op_t *op) {
    if (op->fp) {
        vm_execute_fp(ctx, op);
        return;
    }
    // Registers in transfer order (one per op->size bytes, increasing address)
    uint8_t  regs[16];
    unsigned count = 0;
    if (op->dual) {
        regs[count++] = op->rt[0];
        regs[count++] = op->rt[1];
    } else {
        for (unsigned r = 0; r < 16; r++)
            if (op->reglist & (1u << r))
                regs[count++] = (uint8_t)r;
    }
    uint32_t span = op->size * count;

    // Not supported: loading PC or SP, writing back SP, resuming an
    // interrupted LDM/STM (ICI).
    bool loads_pc_or_sp = false;
    for (unsigned i = 0; i < count; i++)
        if (regs[i] == 13 || regs[i] == 15)
            loads_pc_or_sp = op->load;
    if (count == 0 || loads_pc_or_sp
        || (op->writeback && op->rn == 13)
        || ici_pending(ctx))
        panic_handler();

    // The faulting address must fall inside what we decoded
    uint32_t mmfar = MMFAR;
    if (mmfar - op->addr >= span)   // unsigned: also catches mmfar < addr
        panic_handler();
    if (!op->load && mmap_readonly(op->addr, span))
        panic_handler();            // store into a read-only mapping (SIGSEGV)

    vm_page_in_range(op->addr, span);

    // Stores read every register before writeback changes the base
    uint32_t a = op->addr;
    for (unsigned i = 0; i < count; i++) {
        if (op->load) {
            uint32_t v = vm_load(a, op->size);
            if (op->sign_ext && op->size < 4) {
                uint32_t sign = 1u << (8 * op->size - 1);
                v = (v ^ sign) - sign;
            }
            reg_write(ctx, regs[i], v);
        } else {
            vm_store(a, reg_read(ctx, regs[i]), op->size);
        }
        a += op->size;
    }

    vm_unpin_range(op->addr, span);

    if (op->writeback)
        reg_write(ctx, op->rn, op->new_base);

    advance_pc(ctx, op->len);
}

// VLDR/VSTR/VLDM/VSTM: consecutive S registers, one word each
static void vm_execute_fp(const fault_ctx_t *ctx, const mem_op_t *op) {
    uint32_t span = 4u * op->fp_count;
    if ((op->writeback && op->rn == 13) || ici_pending(ctx))
        panic_handler();
    uint32_t mmfar = MMFAR;
    if (mmfar - op->addr >= span)
        panic_handler();
    if (!op->load && mmap_readonly(op->addr, span))
        panic_handler();

    vm_page_in_range(op->addr, span);
    uint32_t a = op->addr;
    for (unsigned i = 0; i < op->fp_count; i++, a += 4) {
        uint32_t *r = fp_reg(ctx, op->fp_first + i);
        if (op->load)
            *r = vm_load(a, 4);
        else
            vm_store(a, *r, 4);
    }
    vm_unpin_range(op->addr, span);

    if (op->writeback)
        reg_write(ctx, op->rn, op->new_base);
    advance_pc(ctx, op->len);
}

// ---------------------------------------------------------------------------
// Fault entry (called from isr_memmanage in fault_entry.S)
// ---------------------------------------------------------------------------

vm_stats_t vm_stats;

void vm_fault_handler(uint32_t *hw, uint32_t *saved, uint32_t exc_return, uint32_t *fpsave) {
    uint64_t t0 = time_us_64();
    fault_ctx_t ctx = { .hw = hw, .saved = saved, .exc_return = exc_return, .fpsave = fpsave };
    uint32_t cfsr = CFSR;

    // 1. Classify. Ours: a data access fault with a valid address, inside
    //    the virtual region, from thread mode. Anything else (instruction
    //    fetch, stacking fault, stray pointer, access from an ISR) is a real
    //    fault.
    if (!(cfsr & CFSR_DACCVIOL) || !(cfsr & CFSR_MMARVALID))
        panic_handler();
    if (MMFAR - VM_BASE >= VM_SIZE)   // unsigned: also catches MMFAR < VM_BASE
        panic_handler();
    if (!(exc_return & EXC_RETURN_MODE))
        panic_handler();

    // 2. Decode the faulting instruction
    mem_op_t op;
    if (!vm_decode(&ctx, &op))
        panic_handler();

    // 3-7. Page in, transfer, writeback, advance PC
    vm_execute(&ctx, &op);

    // 8. Clear the MemManage status bits (write 1 to clear)
    CFSR = cfsr & CFSR_MMFSR_MASK;

    vm_stats.faults++;
    vm_stats.handler_us += time_us_64() - t0;
}

// The fault handler updates the counters; masking interrupts also masks
// MemManage, so the copy can't be torn. (Doesn't touch VM memory.)
void vm_stats_get(vm_stats_t *out) {
    uint32_t s = save_and_disable_interrupts();
    *out = vm_stats;
    restore_interrupts(s);
}

void vm_stats_reset(void) {
    uint32_t s = save_and_disable_interrupts();
    vm_stats = (vm_stats_t){0};
    restore_interrupts(s);
}

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------

extern void vm_fault_entry(void);   // fault_entry.S

// MAIR attribute indexes, matching the default memory map's types
#define ATTR_CODE    0   // Normal, write-through   (MAIR 0xAA)
#define ATTR_SRAM    1   // Normal, write-back      (MAIR 0xFF)
#define ATTR_DEVICE  2   // Device-nGnRE            (MAIR 0x04)

#define AP_RW_ANY    1u  // read-write, privileged and unprivileged

static void mpu_region(uint32_t n, uint32_t base, uint32_t limit, uint32_t attr, bool xn) {
    MPU_RNR  = n;
    MPU_RBAR = (base & ~0x1Fu) | (AP_RW_ANY << 1) | (xn ? 1u : 0u);   // SH = 0
    MPU_RLAR = (limit & ~0x1Fu) | (attr << 1) | 1u;                  // enable
}

// ARMv8-M has no "no access" permission, so the virtual region can't be
// marked off-limits directly. Instead turn off the default memory map
// (PRIVDEFENA = 0) and give every other part of it a region with its default
// attributes. Any access to an address no region covers, which includes the
// whole virtual region, then raises MemManage. The PPB (0xE0000000-0xE00FFFFF)
// and vector table fetches are never checked by the MPU.
//
//   0  0x00000000-0x1FFFFFFF  Code: ROM, XIP flash/PSRAM   Normal WT
//   1  0x20000000-0x3FFFFFFF  SRAM                         Normal WB
//   2  0x40000000-0x5FFFFFFF  Peripherals                  Device, XN
//      0x60000000-0x9FFFFFFF  (not covered: VM lives here)
//   3  0xA0000000-0xDFFFFFFF  Device, incl. SIO            Device, XN
//   4  0xE0000000-0xFFFFFFFF  System                       Device, XN
#define MPU_REGIONS_USED 5

static void mpu_setup(void) {
    MPU_CTRL = 0;
    __dsb();
    __isb();

    MPU_MAIR0 = (0xAAu << (8 * ATTR_CODE))
              | (0xFFu << (8 * ATTR_SRAM))
              | (0x04u << (8 * ATTR_DEVICE));
    MPU_MAIR1 = 0;

    mpu_region(0, 0x00000000u, 0x1FFFFFFFu, ATTR_CODE,   false);
    mpu_region(1, 0x20000000u, 0x3FFFFFFFu, ATTR_SRAM,   false);
    mpu_region(2, 0x40000000u, 0x5FFFFFFFu, ATTR_DEVICE, true);
    mpu_region(3, 0xA0000000u, 0xDFFFFFFFu, ATTR_DEVICE, true);
    mpu_region(4, 0xE0000000u, 0xFFFFFFFFu, ATTR_DEVICE, true);

    // Disable any regions left over above ours
    uint32_t dregion = (MPU_TYPE >> 8) & 0xFF;
    for (uint32_t n = MPU_REGIONS_USED; n < dregion; n++) {
        MPU_RNR  = n;
        MPU_RLAR = 0;
    }

    SHCSR |= SHCSR_MEMFAULTENA;   // MemManage, not HardFault
    MPU_CTRL = MPU_CTRL_ENABLE;   // PRIVDEFENA = 0, HFNMIENA = 0
    __dsb();
    __isb();
}

vm_err_t vm_init(sd_card_t *card) {
    if ((MPU_TYPE >> 8 & 0xFF) < MPU_REGIONS_USED)
        return VM_ERR_MPU_REGIONS;

    // Someone else's MPU setup (e.g. the SDK's stack guards); ours would
    // replace it. Calling vm_init again is fine: our handler is installed.
    if ((MPU_CTRL & MPU_CTRL_ENABLE)
        && exception_get_vtable_handler(MEMMANAGE_EXCEPTION) != vm_fault_entry)
        return VM_ERR_MPU_IN_USE;

    if (card == NULL || !card->initialized)
        return VM_ERR_CARD;             // sd_init() not called, or it failed

    uint32_t first_block;
    vm_err_t err = swap_open(card, &first_block);
    if (err != VM_OK)
        return err;
    page_init(card, first_block);
    mmap_init(card);

    uint32_t irq = save_and_disable_interrupts();
    exception_set_exclusive_handler(MEMMANAGE_EXCEPTION, vm_fault_entry);
    mpu_setup();
    restore_interrupts(irq);

    vm_heap_init();
    vm_stats_reset();
    return VM_OK;
}

const char *vm_strerror(vm_err_t err) {
    switch (err) {
    case VM_OK:              return "OK";
    case VM_ERR_CARD:        return "SD card not initialized";
    case VM_ERR_NO_FS:       return "no FAT32/exFAT filesystem on the card";
    case VM_ERR_FS:          return "filesystem error setting up the swap file";
    case VM_ERR_SWAP:        return "not enough contiguous free space for the swap file";
    case VM_ERR_MPU_IN_USE:  return "MPU already in use";
    case VM_ERR_MPU_REGIONS: return "MPU has too few regions";
    }
    return "unknown error";
}

// Default: stop with interrupts off. Define your own panic_handler to override.
__attribute__((weak)) void panic_handler(void) {
    __asm volatile ("cpsid i");
    for (;;) { }
}
