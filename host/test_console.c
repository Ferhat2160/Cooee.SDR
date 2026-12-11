/* USB console: log ring (CRLF, drop-when-full, drop count) and command parser. */
#include "console.h"
#include <stdio.h>
#include <string.h>
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static cmd_t feed(cline_t *c, const char *s)
{
    cmd_t last = CMD_NONE;
    for (; *s; ++s) { cmd_t r = cline_feed(c, *s); if (r != CMD_NONE) last = r; }
    return last;
}

int main(void)
{
    char buf[16], out[64];
    cring_t r; cring_init(&r, buf, sizeof buf);

    /* LF becomes CR LF */
    cring_put_crlf(&r, "ab\n", 3);
    uint32_t n = cring_get(&r, out, sizeof out); out[n] = 0;
    CHECK(n == 4 && !strcmp(out, "ab\r\n"), "crlf: got %u '%s'", (unsigned)n, out);

    /* full ring keeps the oldest text and counts what was dropped */
    cring_put_crlf(&r, "0123456789abcdef", 16);
    cring_put_crlf(&r, "XYZ", 3);
    CHECK(cring_used(&r) == 16, "full ring used %u", (unsigned)cring_used(&r));
    CHECK(cring_take_dropped(&r) == 3 && cring_take_dropped(&r) == 0, "drop count");
    n = cring_get(&r, out, sizeof out); out[n] = 0;
    CHECK(!strcmp(out, "0123456789abcdef"), "oldest kept: '%s'", out);

    /* CR LF is never split: one free byte is not enough for "\n" */
    cring_put_crlf(&r, "012345678901234", 15);
    cring_put_crlf(&r, "\n", 1);
    CHECK(cring_used(&r) == 15 && cring_take_dropped(&r) == 1, "CR LF split");
    cring_get(&r, out, sizeof out);

    /* indices wrap freely */
    for (int i = 0; i < 1000; ++i) { cring_put_crlf(&r, "hello\n", 6); n = cring_get(&r, out, sizeof out); }
    out[n] = 0;
    CHECK(!strcmp(out, "hello\r\n") && cring_used(&r) == 0, "wrap: '%s'", out);

    /* commands: case, CR LF / CR / LF endings, backspace, overflow */
    cline_t c; cline_init(&c);
    CHECK(feed(&c, "dfu\r\n") == CMD_DFU, "dfu CRLF");
    CHECK(feed(&c, "DFU\n") == CMD_DFU, "DFU LF");
    CHECK(feed(&c, "help\r") == CMD_HELP, "help");
    CHECK(feed(&c, "?\r") == CMD_HELP, "?");
    CHECK(feed(&c, "ver\r") == CMD_VERSION, "ver");
    CHECK(feed(&c, "dfx\b\x7f" "fu\r") == CMD_DFU, "backspace");
    CHECK(feed(&c, "\r") == CMD_EMPTY, "empty line");
    CHECK(feed(&c, "dfu now\r") == CMD_UNKNOWN, "dfu with junk must not reboot");
    CHECK(feed(&c, "AT\r") == CMD_UNKNOWN, "modem probe");
    CHECK(feed(&c, "dfuuuuuuuuuuuuuuuuuuuuuuuuuuuuuuuuuuuuu\r") == CMD_UNKNOWN, "overflow");
    CHECK(feed(&c, "dfu\r") == CMD_DFU, "recovers after overflow");

    printf("console: %s\n", fails ? "FAILED" : "ring + commands OK");
    return fails != 0;
}
