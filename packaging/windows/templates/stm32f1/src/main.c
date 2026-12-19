#include "stm32f1xx.h"
#include "pin_config.h"

/* Минимальный шаблон под STM32F1 (CMSIS, STM32CubeF1).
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

    /* Пример: мигание PC13 (LED на BluePill). */
    RCC->APB2ENR |= RCC_APB2ENR_IOPCEN;

    GPIOC->CRH &= ~(GPIO_CRH_MODE13 | GPIO_CRH_CNF13);
    GPIOC->CRH |= GPIO_CRH_MODE13_0; /* output, 10 MHz, push-pull */

    for (;;) {
        GPIOC->ODR ^= GPIO_ODR_ODR13;
        delay(200000);
    }
}
