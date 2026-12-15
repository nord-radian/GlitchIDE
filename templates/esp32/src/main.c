/* Точка входа ESP-IDF: app_main вызывается загрузчиком из main(). */
#include <stdio.h>
#include "pin_config.h"

void app_main(void)
{
    pin_config_init();
    printf("hello from glitch\n");
}
