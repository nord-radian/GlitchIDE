#include "MDR32FxQI_config.h"
#include "MDR32FxQI_rst_clk.h"
#include "MDR32FxQI_port.h"
#include "pin_config.h"

/* Минимальный шаблон под Milandr K1986VE92xI (MiniFI).
 * Периферийные заголовки и startup поставляются SDK (MDR32FxQI SPL). */

static void delay(volatile uint32_t count)
{
    while (count--) {
        __NOP();
    }
}

int main(void)
{
    pin_config_init();

    /* Тактирование порта B и мигание светодиодом (пин зависит от платы). */
    RST_CLK_PCLKcmd(RST_CLK_PCLK_RST_CLK | RST_CLK_PCLK_PORTB, ENABLE);

    PORT_InitTypeDef gpio;
    PORT_StructInit(&gpio);
    gpio.PORT_Pin   = PORT_Pin_0;
    gpio.PORT_OE    = PORT_OE_OUT;
    gpio.PORT_FUNC  = PORT_FUNC_PORT;
    gpio.PORT_MODE  = PORT_MODE_DIGITAL;
    gpio.PORT_SPEED = PORT_SPEED_SLOW;
    PORT_Init(MDR_PORTB, &gpio);

    for (;;) {
        PORT_SetBits(MDR_PORTB, PORT_Pin_0);
        delay(200000);
        PORT_ResetBits(MDR_PORTB, PORT_Pin_0);
        delay(200000);
    }
}
