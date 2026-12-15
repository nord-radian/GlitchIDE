#include "stm32f4xx.h"
#include "pin_config.h"

/* Минимальный шаблон под STM32F4 (CMSIS, STM32CubeF4).
 * Стартап и SystemInit поставляются SDK (Cube). */

static void delay(volatile uint32_t count)
{
    while (count--) {
        __NOP();
    }
}

int main(void)
{
    pin_config_init();

    /* Включаем тактирование порта A и мигаем PA5 (LED на Nucleo-F4). */
    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN;

    GPIOA->MODER &= ~(3U << (5 * 2));
    GPIOA->MODER |= (1U << (5 * 2)); /* output */

    for (;;) {
        GPIOA->ODR ^= GPIO_ODR_OD5;
        delay(500000);
    }
}
