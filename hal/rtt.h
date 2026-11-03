/* rtt.h — minimal SEGGER-RTT-compatible up-channel 0 ("Terminal").
 * Read with OpenOCD:  rtt setup 0x20000000 0x20000 "SEGGER RTT"; rtt start;
 *                     rtt server start 9090 0   then  nc localhost 9090 */
#ifndef RTT_H
#define RTT_H
void rtt_write(const char *s, unsigned n);
void rtt_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#endif
