#include <stdint.h>
#include "vm.h"

#define CFSR   (*(volatile uint32_t *)0xE000ED28)
#define MMFAR  (*(volatile uint32_t *)0xE000ED34)
#define MMFAR  (*(volatile uint32_t *)0xE000ED34)

/*
 * vm_fault_handler(uint32_t *hw, uint32_t *saved, uint32_t exc_return)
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
void vm_fault_handler(uint32_t* hw, uint32_t* saved, uint32_t exc_return) {
    // 1. classify: CFSR bits, MMFAR in range, not from an ISR
    uint32_t cfsr = CFSR;
    if ((cfsr & (1u << 1)) && (cfsr & (1u << 7))) {   // DACCVIOL && MMARVALID
        uint32_t addr = MMFAR;
        // 2. decode instruction
        uint16_t* pc = (uint16_t*)hw[6];
        uint16_t halfw1 = pc[0];
        address_struct address_data = {.address_count = 0}; 
        if ((halfw1 >> 11) >= 0x1D) { // 32 bit instruction
            
        } else { // 16 bit instruction
            // Find group
            if ((halfw1 & 0xF800) == 0x4800) ld_literal_pool(address_data); else
            if ((halfw1 & 0xF000) == 0x5000) ld_st_single_registerOff(address_data); else
            if ((halfw1 & 0xE000) == 0x6000) ld_st_single_wordOrByte(address_data); else
            if ((halfw1 & 0xE000) == 0x8000) ld_st_halfW(address_data); else
            if ((halfw1 & 0xF800) == 0xC000) st_multiple(address_data); else
            if ((halfw1 & 0xF800) == 0xC800) ld_multiple(address_data);
            else panic_handler();
        }
        // 3. compute effective address(es); assert matches MMFAR
        uint32_t address = MMFAR; // TODO: Compute ALL addresses for each instruction 
        // 4. ensure page(s) resident (page-in / evict / zero-fill)
//        int pt_i =  


    }
    // 2. decode instruction at hw[6]
    // 3. compute effective address(es); assert matches MMFAR
    // 4. ensure page(s) resident (page-in / evict / zero-fill)
    // 5. perform load/store against cache slot(s)
    // 6. base register writeback, if any
    // 7. advance PC (2 or 4); handle/reject IT block
    // 8. clear CFSR MemManage bits 

}

// TODO
void ld_literal_pool(address_struct a) {}
void ld_st_single_registerOff(address_struct a) {}
void ld_st_single_wordOrByte(address_struct a) {}
void ld_st_halfW(address_struct a) {}
void st_multiple(address_struct a) {}
void ld_multiple(address_struct a) {}


