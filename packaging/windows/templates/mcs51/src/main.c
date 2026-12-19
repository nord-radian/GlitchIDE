/* Минимальный шаблон под MCS-51 (SDCC). */
#include <stdint.h>
#include "pin_config.h"

static void delay(void) {
    volatile uint16_t i;
    for (i = 0; i < 60000u; ++i) {
    }
}

void main(void) {
    pin_config_init();
    for (;;) {
        delay();
    }
}
