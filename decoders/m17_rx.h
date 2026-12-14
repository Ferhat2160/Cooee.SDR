/* m17_rx.h — M17 digital voice/data receiver, phase 1: link setup and packets
 * (main-loop side). Voice (Codec 2) is not decoded yet: streams are reported
 * with their callsigns, type, META text and length.
 *
 * Input: complex int16 baseband at 32 kHz (dsp/sonde_iq.c: the dial frequency at
 * 0 Hz, passband +-10 kHz). Chain:
 *   channel low-pass (25 taps, -6 dB at +-6 kHz: 4FSK +-2.4 kHz at 4800 Bd
 *   with RRC shaping occupies about +-4.8 kHz)
 *   -> FM discriminator (atan2 of z[n] z*[n-1]), scaled so that 800 Hz = 1:
 *      the symbols are then +-1 and +-3
 *   -> RRC matched filter (alpha 0.5, 41 taps = 6.15 symbols at 6.67 samples
 *      per symbol, DC gain 1, so the DC level is the frequency offset)
 *   -> frame sync search at every sample: the 8 sync-burst symbols are read
 *      at the symbol spacing (linear interpolation) and correlated
 *      (Pearson: insensitive to the DC offset from mistuning and to the
 *      deviation) with the LSF, stream and packet sync bursts and the EOT
 *      marker. A peak >= 0.8 (refined to a fraction of a sample) is a frame;
 *      its line fit gives the symbol scale and DC for the frame.
 *   -> 184 payload symbols read at the symbol centres -> soft dibits
 *   -> derandomize -> deinterleave (QPP 45x + 92x^2 mod 368)
 *   -> LSF: depuncture P1, Viterbi (K=5, 0x19/0x17, soft), CRC
 *      stream: LICH = 4 x Golay(24,12) (up to 3 errors each), payload P2 +
 *              Viterbi (frame number + 128 bits)
 *      packet: P3 + Viterbi (25 bytes + EOF / counter), reassembly, CRC
 * In a stream or packet transmission the frame timing is known: a frame whose
 * sync is missed is still decoded where it should be (flywheel), and a stream
 * ends after 6 missed frames (240 ms), at a frame number with the top bit set,
 * or at the EOT marker.
 *
 * False-decode protection: an LSF and a packet are reported only with a good
 * CRC. A stream without its LSF (joined late) is reported only once the six
 * LICH chunks rebuild an LSF with a good CRC.
 *
 * Polarity: fixed by the spec (positive symbols = higher frequency); a receiver
 * cannot tell it from the signal (an inverted LSF sync is the stream sync).
 * m17_rx_set_invert() flips it, for an I/Q path that is the wrong way round.
 *
 * CPU: a new transmission's sync needs a correlation >= 0.9 and a payload whose
 * symbols sit near the four levels (mean squared distance < 0.6; noise is mostly
 * above) before the FEC runs, so noise costs little more than the front end.
 * host/m17_m7 (`make -C host m17_m7`, Unicorn instruction count of an -O2
 * Cortex-M7 build over 23 s: noise, a 2.4 s stream, a packet): ~950
 * instructions per 32 kHz sample = 30 M instr/s = 6.3 % of the 480 MHz M7 at
 * CPI 1; largest 512-sample call 0.68 M instr (1.4 ms).
 * Sensitivity (host/test_m17, AWGN, +-700 Hz, +-80 ppm): every stream start and
 * packet from a CNR (12.5 kHz) of 6 dB; half at 4 dB.
 *
 * Format references: the M17 specification (M17_spec, github.com/M17-Project,
 * 2025-2026: frames, FEC, LSF, packets, addresses). Written from the spec, no
 * code copied.
 *
 * Memory: one heap block of m17_rx_state_size() bytes (19 KB) from m17_rx_create().
 * Portable C11, no platform headers. GPLv3.
 */
#ifndef M17_RX_H
#define M17_RX_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define M17_FS            32000
#define M17_CALL_MAX      15            /* "#" + 9 characters, or "$" + 12 hex digits */
#define M17_TEXT_MAX      52            /* META text: 4 blocks of 13 */
#define M17_PACKET_MAX    823           /* packet data bytes (without the CRC) */

enum { M17_EV_STREAM = 0,               /* a stream began (or was joined: late) */
       M17_EV_TEXT,                     /* the stream's META text is complete */
       M17_EV_STREAM_END,               /* the stream ended */
       M17_EV_PACKET };                 /* a packet with a good CRC */

enum { M17_DT_DATA = 1, M17_DT_VOICE = 2, M17_DT_VOICE_DATA = 3 };
enum { M17_ENC_NONE = 0, M17_ENC_SCRAMBLER = 1, M17_ENC_AES = 2 };
enum { M17_META_TEXT = 0, M17_META_GNSS = 1, M17_META_EXT_CALL = 2 };

typedef struct {
    uint8_t  kind;                      /* M17_EV_* */
    char     src[M17_CALL_MAX + 1], dst[M17_CALL_MAX + 1];
    uint8_t  stream;                    /* TYPE: 1 stream, 0 packet */
    uint8_t  data_type;                 /* M17_DT_* (stream) */
    uint8_t  encryption, subtype;       /* M17_ENC_*; key length or META type */
    uint8_t  can;                       /* channel access number 0..15 */
    uint8_t  late;                      /* LSF rebuilt from the LICH (joined mid-stream) */
    char     ext1[M17_CALL_MAX + 1], ext2[M17_CALL_MAX + 1]; /* extended callsign META: originator, reflector */
    char     text[M17_PACKET_MAX + 1];  /* META text (TEXT, PACKET) or the SMS text (PACKET) */
    uint32_t proto;                     /* PACKET: data type specifier (5 = SMS) */
    uint16_t len;                       /* PACKET: data bytes without the CRC */
    uint16_t frames;                    /* STREAM_END: stream frames received; PACKET: packet frames */
    uint16_t missed;                    /* STREAM_END: frames decoded without a sync (flywheel) */
    float    ber;                       /* channel bit errors corrected by the FEC, fraction */
    float    freq_offset_hz;            /* the signal this far above the dial */
} m17_event_t;

typedef void (*m17_cb_t)(const m17_event_t *e, void *user);

typedef struct m17_rx m17_rx_t;

typedef struct {
    uint32_t syncs;                     /* sync bursts found (any frame type) */
    uint32_t lsf_ok, lsf_bad;           /* LSFs by CRC */
    uint32_t stream_frames, packet_frames;
    uint32_t lich_ok, lich_bad;         /* LICH chunks by Golay */
    uint32_t packets_ok, packets_bad;
    uint32_t eye_rejects;               /* new-transmission syncs not decoded: noise-like payload */
    uint32_t events;
    uint32_t samples;
} m17_stats_t;

/* fs_hz: input rate (SONDE_IQ_FS_OUT = 32000; the filters are fixed for 32 kHz).
 * Returns NULL if out of memory. The callback runs inside m17_rx_process(). */
m17_rx_t *m17_rx_create(float fs_hz, m17_cb_t cb, void *user);
void   m17_rx_destroy(m17_rx_t *rx);
void   m17_rx_reset(m17_rx_t *rx);          /* drop any transmission (e.g. after a retune) */
size_t m17_rx_state_size(void);
void   m17_rx_set_invert(m17_rx_t *rx, bool invert);

/* n complex samples, interleaved re,im int16 (any n). */
void   m17_rx_process(m17_rx_t *rx, const int16_t *iq, size_t n);

/* 1 while a stream or packet transmission is being received */
int    m17_rx_busy(const m17_rx_t *rx);
float  m17_rx_freq_offset_hz(const m17_rx_t *rx);
void   m17_rx_get_stats(const m17_rx_t *rx, m17_stats_t *st);

/* ---- exposed for tests ---- */
uint16_t m17_crc(const uint8_t *d, size_t n);                 /* poly 0x5935, init 0xFFFF */
uint32_t m17_golay24_encode(uint16_t data12);                 /* data << 12 | 11 check bits + parity */
int      m17_golay24_decode(uint32_t cw, uint16_t *data12);   /* errors corrected 0..3, or -1 */
void     m17_callsign_decode(const uint8_t a[6], char out[M17_CALL_MAX + 1]);
bool     m17_callsign_encode(const char *s, uint8_t a[6]);   /* standard, @ALL and #hash */
uint16_t m17_interleave_index(int i);                         /* type4[i] = type3[index(i)] */
int      m17_rand_bit(int i);                                 /* randomizer bit i of 368 */
/* Rate-1/2 K=5 encoder (flushed with 4 zero bits) then puncturing with pattern
 * p[plen]; writes at most out_max bits (one per byte). Returns bits written. */
int      m17_conv_encode(const uint8_t *in_bits, int n, const uint8_t *p, int plen, uint8_t *out, int out_max);
extern const uint8_t m17_p1[61], m17_p2[12], m17_p3[8];
extern const uint16_t m17_sync_lsf, m17_sync_str, m17_sync_pkt, m17_eot;

#endif
