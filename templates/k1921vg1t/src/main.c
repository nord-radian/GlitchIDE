#include <K1921VG1T.h>
#include <system_k1921vg1t.h>

#include "pin_config.h"

int main(void) {
    SystemInit();
    SystemCoreClockUpdate();
    pin_config_init();
    for (;;) {
    }
}
