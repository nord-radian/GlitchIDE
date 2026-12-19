#include <avr/io.h>
#include <util/delay.h>
#include "pin_config.h"

int main(void)
{
    pin_config_init();

    /* Пример: мигание PB5 (Arduino LED на ATmega328P).
     * Для другого МК/пина поменяйте DDR/PORT. */
    DDRB |= (1 << PB5);

    for (;;) {
        PORTB ^= (1 << PB5);
        _delay_ms(500);
    }
}
