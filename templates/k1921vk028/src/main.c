#include "K1921VK028.h"
#include "pin_config.h"

/* Минимальный шаблон под NIIET K1921VK028 (SDK platform).
 * Точка входа вызывается из startup SDK. */

int main(void)
{
    pin_config_init();

    /* Инициализация тактирования/периферии — через функции SDK (plib). */
    for (;;) {
        __NOP();
    }
}
