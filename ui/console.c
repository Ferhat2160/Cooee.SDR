/* console.c — see console.h */
#include "console.h"
#include <string.h>

const char CONSOLE_HELP[] =
    "commands:\r\n"
    "  help     this list\r\n"
    "  ver      firmware version\r\n"
    "  dfu      restart into the STM32 USB DFU bootloader (for dfu-util)\r\n";

void cring_init(cring_t *r, char *buf, uint32_t size_pow2)
{
    r->buf = buf; r->size = size_pow2; r->wr = r->rd = 0; r->dropped = 0;
}

uint32_t cring_used(const cring_t *r) { return r->wr - r->rd; }

static bool put1(cring_t *r, char c)
{
    if (r->wr - r->rd >= r->size) return false;
    r->buf[r->wr & (r->size - 1)] = c;
    __asm volatile("" ::: "memory");      /* data before index (single core, SPSC) */
    r->wr++;
    return true;
}

uint32_t cring_put_crlf(cring_t *r, const char *s, uint32_t n)
{
    uint32_t stored = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (s[i] == '\n') {
            /* keep CR LF together: need room for both */
            if (r->size - (r->wr - r->rd) < 2) { r->dropped += n - i; break; }
            put1(r, '\r'); put1(r, '\n'); stored += 2;
        } else if (put1(r, s[i])) {
            stored++;
        } else {
            r->dropped += n - i;
            break;
        }
    }
    return stored;
}

uint32_t cring_get(cring_t *r, char *out, uint32_t max)
{
    uint32_t n = 0;
    while (n < max && r->rd != r->wr) {
        out[n++] = r->buf[r->rd & (r->size - 1)];
        __asm volatile("" ::: "memory");
        r->rd++;
    }
    return n;
}

uint32_t cring_take_dropped(cring_t *r)
{
    uint32_t d = r->dropped;
    r->dropped -= d;
    return d;
}

void cline_init(cline_t *c) { c->n = 0; c->overflow = false; }

static bool eq(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
        if (x != *b) return false;
    }
    return *a == *b;
}

cmd_t cline_feed(cline_t *c, char ch)
{
    if (ch == '\r' || ch == '\n') {
        if (c->n == 0 && !c->overflow) return ch == '\r' ? CMD_EMPTY : CMD_NONE;   /* LF after CR */
        c->line[c->n] = 0;
        cmd_t r = c->overflow ? CMD_UNKNOWN
                : eq(c->line, "help") || eq(c->line, "?") ? CMD_HELP
                : eq(c->line, "ver") || eq(c->line, "version") ? CMD_VERSION
                : eq(c->line, "dfu") ? CMD_DFU
                : CMD_UNKNOWN;
        cline_init(c);
        return r;
    }
    if (ch == 0x08 || ch == 0x7f) { if (c->n) c->n--; return CMD_NONE; }  /* backspace */
    if ((unsigned char)ch < 0x20) return CMD_NONE;
    if (c->n < sizeof c->line - 1) c->line[c->n++] = ch; else c->overflow = true;
    return CMD_NONE;
}
