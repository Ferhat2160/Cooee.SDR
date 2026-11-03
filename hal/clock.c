/* clock.c — clock tree matching stock 1.10d (recovered at 0x08007a4a..0x08007b1a
 * and PLL2 routine 0x0800786c). */
#include "hal.h"

static uint32_t s_cpu_hz = 64000000u;
uint32_t clock_cpu_hz(void) { return s_cpu_hz; }

void clock_init(void)
{
    /* Rev Y (0x1003) silicon is limited to 400 MHz; rev V runs 480 MHz in VOS0. */
    const bool rev_y = ((DBGMCU->IDCODE >> 16) & 0xffffu) == 0x1003u;
    const uint32_t n1 = rev_y ? 400u : 480u;

    /* Power: LDO, VOS1, then VOS0 via ODEN on rev V */
    PWR->CR3 = (PWR->CR3 & ~(PWR_CR3_SCUEN | PWR_CR3_BYPASS)) | PWR_CR3_LDOEN;
    while (!(PWR->CSR1 & PWR_CSR1_ACTVOSRDY)) {}
    PWR->D3CR = (PWR->D3CR & ~PWR_D3CR_VOS) | (3u << PWR_D3CR_VOS_Pos);
    while (!(PWR->D3CR & PWR_D3CR_VOSRDY)) {}
    if (!rev_y) {
        RCC->APB4ENR |= RCC_APB4ENR_SYSCFGEN; (void)RCC->APB4ENR;
        SYSCFG->PWRCR |= SYSCFG_PWRCR_ODEN;
        while (!(PWR->D3CR & PWR_D3CR_VOSRDY)) {}
    }

    /* HSE: stock sets HSEON, then writes HSEBYP after ready (ignored), i.e. the
     * TCXO is used in oscillator mode. Do the same. */
    RCC->CR |= RCC_CR_HSEON;
    while (!(RCC->CR & RCC_CR_HSERDY)) {}

    /* Flash: 4 WS, WRHIGHFREQ=2 for 240 MHz AXI */
    FLASH->ACR = (FLASH->ACR & ~(FLASH_ACR_LATENCY | FLASH_ACR_WRHIGHFREQ))
               | FLASH_ACR_LATENCY_4WS | (2u << FLASH_ACR_WRHIGHFREQ_Pos);
    while ((FLASH->ACR & FLASH_ACR_LATENCY) != FLASH_ACR_LATENCY_4WS) {}

    /* PLL sources: HSE, DIVM1 = DIVM2 = 11 -> 2 MHz reference */
    RCC->PLLCKSELR = (2u << RCC_PLLCKSELR_PLLSRC_Pos)
                   | (11u << RCC_PLLCKSELR_DIVM1_Pos)
                   | (11u << RCC_PLLCKSELR_DIVM2_Pos)
                   | (0u  << RCC_PLLCKSELR_DIVM3_Pos);
    RCC->PLLCFGR = (1u << RCC_PLLCFGR_PLL1RGE_Pos)            /* 2-4 MHz, wide VCO */
                 | RCC_PLLCFGR_DIVP1EN | RCC_PLLCFGR_DIVQ1EN | RCC_PLLCFGR_DIVR1EN
                 | (1u << RCC_PLLCFGR_PLL2RGE_Pos)
                 | RCC_PLLCFGR_DIVP2EN;
    RCC->PLL1DIVR = ((n1 - 1u) << RCC_PLL1DIVR_N1_Pos) | ((2u - 1u) << RCC_PLL1DIVR_P1_Pos)
                  | ((8u - 1u) << RCC_PLL1DIVR_Q1_Pos) | ((2u - 1u) << RCC_PLL1DIVR_R1_Pos);
    RCC->PLL1FRACR = 0;
    /* PLL2: 2 MHz * 512 / 25 = 40.96 MHz = 256 * 160 kHz (VCO 1024 MHz, as stock) */
    RCC->PLL2DIVR = ((512u - 1u) << RCC_PLL2DIVR_N2_Pos) | ((25u - 1u) << RCC_PLL2DIVR_P2_Pos)
                  | ((2u - 1u) << RCC_PLL2DIVR_Q2_Pos) | ((2u - 1u) << RCC_PLL2DIVR_R2_Pos);
    RCC->PLL2FRACR = 0;
    RCC->CR |= RCC_CR_PLL1ON | RCC_CR_PLL2ON;
    while (!(RCC->CR & RCC_CR_PLL1RDY)) {}
    while (!(RCC->CR & RCC_CR_PLL2RDY)) {}

    /* Bus dividers: CPU /1, AXI/AHB /2, APB /2 */
    RCC->D1CFGR = (0u << RCC_D1CFGR_D1CPRE_Pos) | (0x8u << RCC_D1CFGR_HPRE_Pos) | (0x4u << RCC_D1CFGR_D1PPRE_Pos);
    RCC->D2CFGR = (0x4u << RCC_D2CFGR_D2PPRE1_Pos) | (0x4u << RCC_D2CFGR_D2PPRE2_Pos);
    RCC->D3CFGR = (0x4u << RCC_D3CFGR_D3PPRE_Pos);
    RCC->CFGR = (RCC->CFGR & ~RCC_CFGR_SW) | (3u << RCC_CFGR_SW_Pos);
    while (((RCC->CFGR & RCC_CFGR_SWS) >> RCC_CFGR_SWS_Pos) != 3u) {}

    /* Kernel clocks: SAI1 <- PLL2P (stock), USB <- HSI48 (stock) */
    RCC->D2CCIP1R = (RCC->D2CCIP1R & ~RCC_D2CCIP1R_SAI1SEL) | (1u << RCC_D2CCIP1R_SAI1SEL_Pos);
    RCC->CR |= RCC_CR_HSI48ON;
    while (!(RCC->CR & RCC_CR_HSI48RDY)) {}
    RCC->D2CCIP2R = (RCC->D2CCIP2R & ~RCC_D2CCIP2R_USBSEL) | (3u << RCC_D2CCIP2R_USBSEL_Pos);

    s_cpu_hz = n1 * 1000000u;
    SystemCoreClock = s_cpu_hz;
}
