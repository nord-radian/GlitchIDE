#include <K1921VG015.h>
#include <stdint.h>
#include <system_k1921vg015.h>

#include "pin_config.h"

int main(void) {
    SystemInit();
    SystemCoreClockUpdate();
    pin_config_init();
    for (;;) {
    }
}
