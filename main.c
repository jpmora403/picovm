#include <stdio.h>
#include "page.h"

#ifdef LIB_PICO_STDLIB
#include "pico/stdlib.h"
#endif

int main(void) {
    int x = 6;

#ifdef LIB_PICO_STDLIB
    stdio_init_all();
    while (true) {
        printf("output: %d\n", testPage(x));
        sleep_ms(1000);
    }
#else
    printf("output: %d\n", testPage(x));
    return 0;
#endif
}
