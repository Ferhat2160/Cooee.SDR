/* console.c — see console.h */
#include "console.h"
#include <string.h>

const char CONSOLE_HELP[] =
    "commands:\r\n"
    "  help     this list\r\n"
    "  ver      firmware version\r\n"
    "  dfu      restart into the STM32 USB DFU bootloader (for dfu-util)\r\n"
    "  gain N   tuner IF gain, 0..59 dB (stock default 40); 60 = AGC\r\n"
    "  att N    front-end attenuator, 0..31 dB\r\n"
    "  lna on|off|auto  tuner LNA gain reduction (auto: on 1.8-4.5 MHz, against\r\n"
    "                medium-wave mixing on 160/80 m without the HF board)\r\n"
    "  mixer on|off  tuner mixer gain reduction\r\n"
    "  tune N   tune to N kHz (100..2000000)\r\n"
    "  tone on|off   1 kHz test tone to the codec instead of the receiver audio\r\n"
    "  spk on|off    speaker amplifier enable (PE1)\r\n"
    "  codec R V     write codec register R (0..79) = V (0..0x1ff); 0x.. accepted\r\n"
    "  out hp|spk|both  audio output (as the stock output selector)\r\n"
    "  preamp on|off RF preamp (PE0, stock HARD menu PREAMP)\r\n"
    "  mode am|usb|lsb|nfm|wfm|cw|sam  demodulator\r\n"
    "  dec off|cw|rtty|ft8|ft4|wspr|sonde|horus|aprs|ais|pocsag|sstv|mesh|navtex|wefax|m17|ism\r\n"
#if COOEE_NN
    "      (sonde types: dec rs41|imet|c50; neural CW / RTTY: dec cwdeep|rttydeep)\r\n"
#else
    "      (sonde types: dec rs41|imet|c50)\r\n"
#endif
    "                decoder\r\n"
    "  mem N HZ MODE BAND memory N (1..64) = HZ in MODE (am|usb|lsb|nfm|wfm|cw|sam);\r\n"
    "  mem N off     clear memory N\r\n"
    "  mycall CALL   your call sign (FT8/FT4 a-priori decoding), up to 8 characters\r\n"
    "  qth LOCATOR   your Maidenhead locator (balloon distance/bearing), e.g. PF95hb\r\n"
    "  presel N      force HF-board filter bits (0x1c LPF 500k, 0x16 0.5-1.5M,\r\n"
    "                0x02 1.5-4.5M, 0x08 HPF 4.5M, 0 none) until the next tune\r\n"
    "  utc MS [DAY]  set the clock: UTC ms since midnight, and the date as days since\r\n"
    "                1970-01-01 (make settime sends both; without DAY the date is kept)\r\n"
    "  status        boot report again: FRAM, settings, RTC, battery, receiver\r\n"
    "  flashinfo     flash size, option bytes, bank protection (read only)\r\n"
#if COOEE_NN
    "  nnbench       time one 8 s run of the CW-DEEP and RTTY-DEEP networks (stalls ~3 s)\r\n"
#endif
    "  nrbench       time the voice noise-reduction network (2 s of hops)\r\n"
    "  save          save the settings to FRAM now\r\n"
    "  fram ADDR     hex dump of 32 FRAM bytes (read only)\r\n"
    "  framscan      per 1 KB FRAM block: blank (00/ff) or used, highest used byte\r\n"
    "  usbaudio      restart once with USB audio (16 kHz audio + 160 kHz I/Q);\r\n"
    "                any reset returns to the normal USB layout\r\n";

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

/* decimal or 0x-hex, non-negative, up to INT32_MAX (frequencies to 2 GHz) */
static bool number(const char *p, int32_t *out)
{
    int64_t v = 0; int nd = 0;
    bool hex = p[0] == '0' && (p[1] == 'x' || p[1] == 'X');
    if (hex) p += 2;
    for (; *p; ++p, ++nd) {
        int d = *p >= '0' && *p <= '9' ? *p - '0'
              : hex && *p >= 'a' && *p <= 'f' ? *p - 'a' + 10
              : hex && *p >= 'A' && *p <= 'F' ? *p - 'A' + 10 : -1;
        if (d < 0 || nd >= 10) return false;
        v = v * (hex ? 16 : 10) + d;
        if (v > INT32_MAX) return false;
    }
    if (!nd) return false;
    *out = (int32_t)v;
    return true;
}

/* "word" or "word arg [arg2]": arg is a number or on/off */
static cmd_t parse(cline_t *c)
{
    char *sp = c->line;
    while (*sp && *sp != ' ') sp++;
    const char *argp = NULL;
    if (*sp) { *sp = 0; argp = sp + 1; while (*argp == ' ') argp++; if (!*argp) argp = NULL; }
    const char *w = c->line;

    if (argp && (eq(w, "mycall") || eq(w, "qth"))) {   /* up to 8 characters, packed 4 + 4 into arg/arg2 */
        bool qth = eq(w, "qth");
        uint32_t a[2] = { 0, 0 };
        for (int i = 0; argp[i]; ++i) {
            char ch = argp[i];
            if (i >= 8 || !((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '/'))
                return CMD_BADARG;
            if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
            a[i / 4] |= (uint32_t)(uint8_t)ch << (8 * (i % 4));
        }
        c->arg = (int32_t)a[0]; c->arg2 = (int32_t)a[1];
        return qth ? CMD_QTH : CMD_MYCALL;
    }
    if (argp && eq(w, "dec")) {
        static const char *const D[] = { "off", "cw", "rtty", "ft8", "ft4", "wspr", "sonde", "horus",
                                         "aprs", "ais", "pocsag", "sstv", "mesh", "navtex", "wefax", "m17", "ism" };
        static const char *const SN[] = { "rs41", "imet", "c50" };      /* SONDE with its type: arg = DEC_SONDE | (type + 1) << 8 */
        /* CW and RTTY with their variant: arg = DEC_CW or DEC_RTTY | (1 + deep) << 16 */
        if (eq(argp, "cw")) { c->arg = 1 | 1 << 16; return CMD_DEC; }
#if COOEE_NN
        if (eq(argp, "cwdeep")) { c->arg = 1 | 2 << 16; return CMD_DEC; }
#endif
        if (eq(argp, "rtty")) { c->arg = 2 | 1 << 16; return CMD_DEC; }
#if COOEE_NN
        if (eq(argp, "rttydeep")) { c->arg = 2 | 2 << 16; return CMD_DEC; }
#endif
        for (int i = 0; i < (int)(sizeof D / sizeof D[0]); ++i) if (eq(argp, D[i])) { c->arg = i; return CMD_DEC; }
        for (int i = 0; i < 3; ++i) if (eq(argp, SN[i])) { c->arg = 6 | (i + 1) << 8; return CMD_DEC; }
        return CMD_BADARG;
    }
    if (argp && eq(w, "mem")) {                     /* mem N HZ MODE | mem N off */
        static const char *const M[] = { "am", "usb", "lsb", "nfm", "wfm", "cw", "sam" };
        char *a = (char *)argp, *b, *m = NULL;
        for (b = a; *b && *b != ' '; ++b) {}
        if (!*b) return CMD_BADARG;
        *b++ = 0; while (*b == ' ') b++;
        int32_t n, hz = 0, mode = -1;
        if (!number(a, &n) || n < 1 || n > 50) return CMD_BADARG;
        if (eq(b, "off")) mode = -1;
        else {
            for (m = b; *m && *m != ' '; ++m) {}
            if (!*m) return CMD_BADARG;
            *m++ = 0; while (*m == ' ') m++;
            if (!number(b, &hz) || hz < 50000 || hz > 2000000000) return CMD_BADARG;
            for (int i = 0; i < 7; ++i) if (eq(m, M[i])) mode = i;
            if (mode < 0) return CMD_BADARG;
        }
        c->arg = n | ((mode + 1) << 8); c->arg2 = hz;
        return CMD_MEM;
    }
    if (argp && eq(w, "mode")) {          /* arg: 0 AM, 1 USB, 2 LSB */
        if (eq(argp, "am")) c->arg = 0; else if (eq(argp, "usb")) c->arg = 1;
        else if (eq(argp, "lsb")) c->arg = 2; else if (eq(argp, "nfm")) c->arg = 3;
        else if (eq(argp, "wfm")) c->arg = 4; else if (eq(argp, "cw")) c->arg = 5;
        else if (eq(argp, "sam")) c->arg = 6; else return CMD_BADARG;
        return CMD_MODE;
    }
    if (argp && eq(w, "out")) {
        if (eq(argp, "hp")) c->arg = 0; else if (eq(argp, "spk")) c->arg = 1;
        else if (eq(argp, "both")) c->arg = 2; else return CMD_BADARG;
        return CMD_OUT;
    }
    if (!argp) {
        if (eq(w, "help") || eq(w, "?")) return CMD_HELP;
        if (eq(w, "ver") || eq(w, "version")) return CMD_VERSION;
        if (eq(w, "dfu")) return CMD_DFU;
        if (eq(w, "status")) return CMD_STATUS;
        if (eq(w, "flashinfo")) return CMD_FLASHINFO;
#if COOEE_NN
        if (eq(w, "nnbench")) return CMD_NNBENCH;
#endif
        if (eq(w, "nrbench")) return CMD_NRBENCH;
        if (eq(w, "save")) return CMD_SAVE;
        if (eq(w, "framscan")) return CMD_FRAMSCAN;
        if (eq(w, "usbaudio")) return CMD_USBAUDIO;
    }
    static const struct { const char *name; cmd_t cmd; int32_t lo, hi; bool onoff; } T[] = {
        { "gain", CMD_GAIN, 0, 60, false }, { "att", CMD_ATT, 0, 31, false },
        { "lna", CMD_LNA, 0, 2, true }, { "mixer", CMD_MIXER, 0, 1, true },
        { "tune", CMD_TUNE, 100, 2000000, false },
        { "utc", CMD_UTC, 0, 86399999, false },
        { "presel", CMD_PRESEL, 0, 0x1e, false },
        { "tone", CMD_TONE, 0, 1, true }, { "spk", CMD_SPK, 0, 1, true },
        { "preamp", CMD_PREAMP, 0, 1, true },
        { "codec", CMD_CODEC, 0, 79, false },
        { "fram", CMD_FRAM, 0, 0xffff, false },
    };
    for (unsigned i = 0; i < sizeof T / sizeof T[0]; ++i) {
        if (!eq(w, T[i].name)) continue;
        if (!argp) return CMD_BADARG;
        char *a2 = NULL;
        if (T[i].cmd == CMD_UTC) {                       /* a second number, the day, is optional */
            char *q = (char *)argp;
            while (*q && *q != ' ') q++;
            c->arg2 = -1;
            if (*q) {
                *q = 0; char *d = q + 1; while (*d == ' ') d++;
                int32_t day;                             /* 2024-01-01 .. 2099-12-31 */
                if (!number(d, &day) || day < 19723 || day > 47481) return CMD_BADARG;
                c->arg2 = day;
            }
        }
        if (T[i].cmd == CMD_CODEC) {                     /* two numbers */
            char *q = (char *)argp;
            while (*q && *q != ' ') q++;
            if (!*q) return CMD_BADARG;
            *q = 0; a2 = q + 1; while (*a2 == ' ') a2++;
        }
        int32_t v;
        if (T[i].onoff && eq(argp, "on")) v = 1;
        else if (T[i].onoff && eq(argp, "off")) v = 0;
        else if (T[i].cmd == CMD_LNA && eq(argp, "auto")) v = 2;
        else if (!number(argp, &v)) return CMD_BADARG;
        if (v < T[i].lo || v > T[i].hi) return CMD_BADARG;
        if (a2) {
            int32_t v2;
            if (!number(a2, &v2) || v2 > 0x1ff) return CMD_BADARG;
            c->arg2 = v2;
        }
        c->arg = v;
        return T[i].cmd;
    }
    return CMD_UNKNOWN;
}

cmd_t cline_feed(cline_t *c, char ch)
{
    if (ch == '\r' || ch == '\n') {
        if (c->n == 0 && !c->overflow) return ch == '\r' ? CMD_EMPTY : CMD_NONE;   /* LF after CR */
        c->line[c->n] = 0;
        cmd_t r = c->overflow ? CMD_UNKNOWN : parse(c);
        c->n = 0; c->overflow = false;
        return r;
    }
    if (ch == 0x08 || ch == 0x7f) { if (c->n) c->n--; return CMD_NONE; }  /* backspace */
    if ((unsigned char)ch < 0x20) return CMD_NONE;
    if (c->n < sizeof c->line - 1) c->line[c->n++] = ch; else c->overflow = true;
    return CMD_NONE;
}
