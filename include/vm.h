#include <stdint.h>

void vm_fault_handler(uint32_t* hw, uint32_t* saved, uint32_t exc_return);

typedef struct {
    int address_count;
    uint32_t addresses[2];
} address_struct;

void ld_literal_pool(address_struct a);
void ld_st_single_registerOff(address_struct a);
void ld_st_single_wordOrByte(address_struct a);
void ld_st_halfW(address_struct a);
void st_multiple(address_struct a);
void ld_multiple(address_struct a);

void panic_handler(void);

