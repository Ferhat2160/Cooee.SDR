/* usb_cdc.c — USB serial log + console on USB2_OTG_FS, using TinyUSB.
 *
 * Hardware set-up as stock 1.10d (USB MSP init 0x0800c78c, pins 0x0800a87c):
 *   PWR_CR3.USB33DEN (USB voltage detector), RCC_AHB1ENR.USB2OTGFSEN,
 *   PA11/PA12 alternate function 10, kernel clock HSI48 (clock.c).
 *   Stock runs the OTG_FS IRQ (101) at priority 1; here it is 5, below the SAI
 *   DMA (3) and encoders (4), so USB traffic can never delay the audio path.
 * TinyUSB's tud_task() runs in a lowest-priority software interrupt (SWPMI1's
 * vector, a peripheral this board does not use), pended from SysTick every 1 ms,
 * so the port stays responsive while the main loop is busy decoding FT8.
 *
 * Log: everything rtt_write() logs is also queued here (ui/console.c ring) and
 * sent once a terminal opens the port (DTR set). Console commands: help, ver, dfu. */
#include "hal.h"
#include "rtt.h"
#include "tusb.h"
#include "console.h"
#include <string.h>

#ifndef FW_GIT_REV
#define FW_GIT_REV "unknown"
#endif

#define PUMP_IRQn       SWPMI1_IRQn
#define PUMP_IRQHandler SWPMI1_IRQHandler

static char    s_logbuf[8192];
static cring_t s_log = { s_logbuf, sizeof s_logbuf, 0, 0, 0 };
static cline_t s_cmd;
static bool    s_ready;
static volatile uint32_t s_dfu_at;           /* board_millis() deadline, 0 = none */
/* radio commands for the main loop: single-producer (this IRQ) / single-consumer
 * (main loop) queue, so several lines sent at once are all applied in order */
#define REQ_N 8u
static struct { cmd_t c; int32_t a, a2; } s_rq[REQ_N];
static volatile uint32_t s_rq_wr, s_rq_rd;

bool usb_take_request(int *cmd, int32_t *arg, int32_t *arg2)
{
    uint32_t rd = s_rq_rd;
    if (rd == s_rq_wr) return false;
    __DMB();
    *cmd = (int)s_rq[rd % REQ_N].c; *arg = s_rq[rd % REQ_N].a; *arg2 = s_rq[rd % REQ_N].a2;
    __DMB();
    s_rq_rd = rd + 1;
    return true;
}

uint32_t tusb_time_millis_api(void) { return board_millis(); }

void usb_log_write(const char *s, unsigned n)
{
    uint32_t pm = __get_PRIMASK();
    __disable_irq();
    cring_put_crlf(&s_log, s, n);
    __set_PRIMASK(pm);
}

static void reply(const char *s)                       /* from the pump only */
{
    usb_log_write(s, (unsigned)strlen(s));
}

void usb_init(void)
{
    RCC->AHB4ENR |= RCC_AHB4ENR_GPIOAEN; (void)RCC->AHB4ENR;
    for (uint32_t p = 11; p <= 12; ++p) {
        GPIOA->AFR[1]  = (GPIOA->AFR[1] & ~(0xfu << ((p - 8) * 4))) | (10u << ((p - 8) * 4));
        GPIOA->OSPEEDR |= 3u << (2 * p);
        GPIOA->PUPDR  &= ~(3u << (2 * p));
        GPIOA->MODER   = (GPIOA->MODER & ~(3u << (2 * p))) | (2u << (2 * p));
    }
    PWR->CR3 |= PWR_CR3_USB33DEN;
    for (uint32_t t0 = board_millis(); !(PWR->CR3 & PWR_CR3_USB33RDY) && board_millis() - t0 < 50;) {}
    RCC->AHB1ENR |= RCC_AHB1ENR_USB2OTGFSEN; (void)RCC->AHB1ENR;

    cline_init(&s_cmd);
    NVIC_SetPriority(OTG_FS_IRQn, 5);
    NVIC_SetPriority(PUMP_IRQn, 15);

    const tusb_rhport_init_t dev = { .role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL };
    s_ready = tusb_init(0, &dev);
    NVIC_EnableIRQ(PUMP_IRQn);
    rtt_printf("USB serial: %s (log/console on the 'Malahit-DSP (open firmware)' port)\n",
               s_ready ? "started" : "INIT FAILED");
}

void usb_tick_1khz(void) { if (s_ready) NVIC_SetPendingIRQ(PUMP_IRQn); }

void OTG_FS_IRQHandler(void) { tusb_int_handler(0, true); }

static void do_command(cmd_t c)
{
    switch (c) {
    case CMD_HELP:    reply(CONSOLE_HELP); break;
    case CMD_VERSION: reply("Malahit open firmware " FW_GIT_REV ", built " __DATE__ " " __TIME__ "\n"); break;
    case CMD_DFU:
        reply("restarting into the DFU bootloader (dfu-util -l should show 0483:df11)\n");
        s_dfu_at = board_millis() + 200u;          /* let the reply go out first */
        if (!s_dfu_at) s_dfu_at = 1;
        break;
    case CMD_UNKNOWN: reply("unknown command, type help\n"); break;
    case CMD_BADARG:  reply("missing or out-of-range value, type help\n"); break;
    case CMD_GAIN: case CMD_ATT: case CMD_LNA: case CMD_MIXER: case CMD_TUNE:
    case CMD_TONE: case CMD_SPK: case CMD_CODEC: case CMD_OUT: case CMD_PREAMP: case CMD_MODE: case CMD_UTC: case CMD_PRESEL:
    {
        uint32_t wr = s_rq_wr;
        if (wr - s_rq_rd >= REQ_N) { reply("busy, try again\n"); break; }
        s_rq[wr % REQ_N].c = c; s_rq[wr % REQ_N].a = s_cmd.arg; s_rq[wr % REQ_N].a2 = s_cmd.arg2;
        __DMB();
        s_rq_wr = wr + 1;                          /* the main loop applies it and logs the result */
        return;                                    /* prompt follows the main loop's log line */
    }
    default: break;
    }
    if (c != CMD_NONE) reply("> ");
}

void PUMP_IRQHandler(void)
{
    tud_task();
    if (s_dfu_at && (int32_t)(board_millis() - s_dfu_at) >= 0) dfu_reboot();
    /* A terminal has just opened the port: wait before sending. Until the host
     * program has set raw mode it may flush its input (pyserial does) or the
     * tty may echo our text back, and stty opens/closes the port in between. */
    static uint32_t s_open_at;
    char tmp[64];
    if (!tud_cdc_connected()) { s_open_at = 0; return; }
    if (!s_open_at) s_open_at = board_millis() | 1u;
    if (board_millis() - s_open_at < 250u) {
        while (tud_cdc_available()) tud_cdc_read(tmp, sizeof tmp);    /* echoes, line noise */
        return;
    }

    while (tud_cdc_available()) {
        uint32_t n = tud_cdc_read(tmp, sizeof tmp);
        for (uint32_t i = 0; i < n; ++i) {
            char e[2] = { tmp[i], 0 };
            if (tmp[i] == '\r') reply("\n");                       /* echo */
            else if (tmp[i] >= 0x20 && tmp[i] < 0x7f) reply(e);
            do_command(cline_feed(&s_cmd, tmp[i]));
        }
    }

    uint32_t room = tud_cdc_write_available();
    while (room) {
        uint32_t n = cring_get(&s_log, tmp, room < sizeof tmp ? room : sizeof tmp);
        if (!n) break;
        room -= tud_cdc_write(tmp, n);
    }
    /* the ring keeps the oldest text, so the loss happened after what was just sent */
    if (cring_used(&s_log) == 0 && room > 48) {
        uint32_t lost = cring_take_dropped(&s_log);
        if (lost) {
            char m[48] = "\r\n[log: ";
            int k = (int)strlen(m), d = 0;
            char num[12]; do { num[d++] = (char)('0' + lost % 10u); lost /= 10u; } while (lost);
            while (d) m[k++] = num[--d];
            memcpy(m + k, " bytes dropped]\r\n", 18);
            tud_cdc_write(m, (uint32_t)strlen(m));
        }
    }
    tud_cdc_write_flush();
}
