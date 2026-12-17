#include <stdio.h>
#include "vm.h"

#ifdef LIB_PICO_STDLIB
#include "pico/stdlib.h"
#endif

int main(void) {
#ifdef LIB_PICO_STDLIB
    stdio_init_all();
    while (true)
        sleep_ms(1000);
#else
    return 0;
#endif
}
