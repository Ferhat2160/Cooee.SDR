/* qrcode.h — a small QR code encoder (ISO/IEC 18004): byte mode, error correction
 * level M, versions 1-3 (21, 25 or 29 modules; up to 14, 26 or 42 bytes of text):
 * enough for a "geo:lat,lon" URI. All eight masks are tried and the one with the
 * lowest penalty (the standard's four rules) is kept.
 *
 * Written from the standard for this project; no code copied. Portable C11, no
 * allocation, no platform headers. GPLv3. */
#ifndef QRCODE_H
#define QRCODE_H

#include <stdint.h>
#include <stddef.h>

#define QR_MAX_SIZE 29                      /* version 3 */

/* Encode text (at most 42 bytes). m[r * size + c] = 1 for a dark module; *size is
 * 21, 25 or 29. Returns the version (1-3), or 0 if the text is too long. The quiet
 * zone (4 light modules round the symbol) is the caller's to draw. */
int qr_encode(const char *text, uint8_t m[QR_MAX_SIZE * QR_MAX_SIZE], int *size);

/* exposed for tests */
void     qr_rs_ecc(const uint8_t *data, int ndata, uint8_t *ecc, int necc);   /* Reed-Solomon remainder */
uint16_t qr_format_bits(int ecl_bits, int mask);    /* 15 bits as placed: BCH(15,5), XOR 0x5412 */

#endif
