/* Минимальный шаблон под MCS-51 (SDCC). */
#include <stdint.h>

static void delay(void) {
    volatile uint16_t i;
    for (i = 0; i < 60000u; ++i) {
    }
}

void main(void) {
    for (;;) {
        delay();
    }
}
