#ifndef VM_H
#define VM_H

#include <stdint.h>

// MemManage fault handler; called from isr_memmanage (fault_entry.S)
void vm_fault_handler(uint32_t *hw, uint32_t *saved, uint32_t exc_return);

// Called on a fault the VM can't handle. The library's default disables
// interrupts and loops; define your own to override it.
void panic_handler(void);

#endif // VM_H
