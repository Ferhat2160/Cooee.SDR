/* input.c — encoders, encoder push button, power button. Configuration as stock
 * 1.10d (0x0800f778): PC0..PC3 inputs with pull-up, SYSCFG EXTICR1 = port C for
 * lines 0..3, EXTI rising+falling, CPU interrupt mask set; handlers clear the
 * pending bit and run the quadrature table on the pin pair.
 *   ENC1 (tuning, "ENC_FREQ")  PC0/PC1 -> EXTI0/1
 *   ENC2 (volume, "ENC_VOL")   PC2/PC3 -> EXTI2/3
 *   ENC_BUT  PA1  (boot code treats it low = pressed: 0x08007a34)
 *   WAKEUP   PC13 (SW3 power button on the schematic; stock saves settings when it
 *                  reads high, 0x0800f6f0). Read-only here: no power-off yet. */
#include "hal.h"
#include "encoder.h"

encoder_t g_enc_tune, g_enc_vol;

static uint8_t ab(int pair) { return (uint8_t)((GPIOC->IDR >> (pair * 2)) & 3u); }

void input_init(bool rev1, bool rev2)
{
    for (uint32_t p = 0; p <= 3; ++p) {
        GPIOC->MODER &= ~(3u << (2 * p));
        GPIOC->PUPDR = (GPIOC->PUPDR & ~(3u << (2 * p))) | (1u << (2 * p));
    }
    GPIOA->MODER &= ~(3u << 2);  GPIOA->PUPDR = (GPIOA->PUPDR & ~(3u << 2)) | (1u << 2);   /* PA1 */
    GPIOC->MODER &= ~(3u << 26); GPIOC->PUPDR &= ~(3u << 26);                              /* PC13 */
    RCC->APB4ENR |= RCC_APB4ENR_SYSCFGEN; (void)RCC->APB4ENR;
    SYSCFG->EXTICR[0] = (SYSCFG->EXTICR[0] & ~0xffffu) | 0x2222u;                         /* lines 0..3 <- port C */
    enc_init(&g_enc_tune, ab(0), rev1);
    enc_init(&g_enc_vol,  ab(1), rev2);
    EXTI->RTSR1 |= 0xfu; EXTI->FTSR1 |= 0xfu;
    EXTI_D1->PR1 = 0xfu;
    EXTI_D1->IMR1 |= 0xfu;
    const IRQn_Type irq[4] = { EXTI0_IRQn, EXTI1_IRQn, EXTI2_IRQn, EXTI3_IRQn };
    for (int i = 0; i < 4; ++i) { NVIC_SetPriority(irq[i], 4); NVIC_EnableIRQ(irq[i]); }
}

static void handle(uint32_t line)
{
    if (!(EXTI_D1->PR1 & (1u << line))) return;
    EXTI_D1->PR1 = 1u << line;
    if (line < 2) enc_edge(&g_enc_tune, ab(0)); else enc_edge(&g_enc_vol, ab(1));
}
void EXTI0_IRQHandler(void) { handle(0); }
void EXTI1_IRQHandler(void) { handle(1); }
void EXTI2_IRQHandler(void) { handle(2); }
void EXTI3_IRQHandler(void) { handle(3); }

int32_t input_take(encoder_t *e)
{
    __disable_irq();
    int32_t d = enc_take_detents(e);
    __enable_irq();
    return d;
}
bool input_enc_button(void) { return !(GPIOA->IDR & (1u << 1)); }
bool input_power_button(void) { return (GPIOC->IDR >> 13) & 1u; }
