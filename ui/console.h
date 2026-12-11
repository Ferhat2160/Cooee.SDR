/* console.h — USB serial console, portable part (host-testable, no CMSIS).
 *
 * Log ring: the firmware writes log text with cring_put_crlf() (main context);
 * the USB pump drains it with cring_get(). When nobody is reading, new text is
 * dropped (the oldest text, normally the boot log, is kept) and counted, so the
 * reader can be told how much was lost.
 *
 * Command line: bytes typed on the terminal are fed to cline_feed(); a finished
 * line (CR or LF) returns the command. Commands are case-insensitive. */
#ifndef CONSOLE_H
#define CONSOLE_H
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    char *buf;
    uint32_t size;               /* power of two */
    volatile uint32_t wr, rd;    /* free-running indices */
    volatile uint32_t dropped;   /* bytes lost since the reader last took the count */
} cring_t;

void     cring_init(cring_t *r, char *buf, uint32_t size_pow2);
uint32_t cring_used(const cring_t *r);
/* copies s, turning "\n" into "\r\n"; drops what does not fit (whole log line
 * granularity is not guaranteed). Returns bytes stored. */
uint32_t cring_put_crlf(cring_t *r, const char *s, uint32_t n);
uint32_t cring_get(cring_t *r, char *out, uint32_t max);
uint32_t cring_take_dropped(cring_t *r);

typedef enum { CMD_NONE, CMD_EMPTY, CMD_HELP, CMD_VERSION, CMD_DFU, CMD_UNKNOWN } cmd_t;

typedef struct {
    char line[24];
    uint8_t n;
    bool overflow;
} cline_t;

void  cline_init(cline_t *c);
/* feed one received byte; returns CMD_NONE until a line ends */
cmd_t cline_feed(cline_t *c, char ch);

extern const char CONSOLE_HELP[];
#endif
