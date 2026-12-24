/* settings.h — everything the receiver remembers (stock: FRAM, saved on power-off
 * and by the "settings changed" indicator). Portable: no hardware access; the
 * caller supplies the storage functions. The layout is our own (stock's FRAM layout
 * is not used): one 1 KB record at 0x4000 of the 32 KB FM25W256. Bench scan of the
 * owner's FRAM after stock use (console `framscan`): stock data in 0x0000-0x0C7F and
 * 0x7000-0x7FFF, 0x1000-0x6FFF all 0xFF. We write only if our area is blank or
 * already ours. */
#ifndef SETTINGS_H
#define SETTINGS_H
#include <stdint.h>
#include <stdbool.h>

#define SET_FRAM_ADDR   0x4000u
#define SET_FRAM_SIZE   0x0400u
#define SET_MAGIC       0x4D4C4831u          /* "MLH1" */
#define SET_VERSION     1u
enum { NR_TYPE_SPECTRAL = 0, NR_TYPE_NEURAL, NR_TYPE_COUNT };
#ifndef COOEE_HN
#define COOEE_HN 1                           /* 0: no neural NR in this build (make HN=0, NN=1) */
#endif
#define SET_NMEM        64u                  /* BAND memory cells: 4 pages of 16 (BAND > MEMORIES) */
#define SET_NMEM_A      50u                  /* the first 50 in mem[] (the first records' layout), the rest in mem_b[] */
#define SET_MEM_NAVTEX  32u                  /* page 3: NAVTEX / HF MSI (defaults) */
#define SET_MEM_WEFAX   48u                  /* page 4: BoM radiofax VMC, VMW (defaults) */

/* demodulators, in MODE-menu order */
enum { DM_AM = 0, DM_LSB, DM_USB, DM_NFM, DM_WFM, DM_CW, DM_SAM, DM_COUNT };
/* decoders, cycled by the MODE-menu Decoder button */
enum { DEC_OFF = 0, DEC_CW, DEC_RTTY, DEC_FT8, DEC_FT4, DEC_WSPR, DEC_SONDE, DEC_HORUS,
       DEC_APRS, DEC_AIS, DEC_POCSAG, DEC_SSTV, DEC_MESH, DEC_NAVTEX, DEC_WEFAX, DEC_M17, DEC_ISM, DEC_COUNT };
/* radiosonde type for DEC_SONDE (SONDE screen) */
enum { SONDE_RS41 = 0, SONDE_IMET4, SONDE_C50, SONDE_COUNT };
/* touch feedback (HARD > Haptic): bit 0 a click in the audio, bit 1 a screen flash */
enum { HAPTIC_OFF = 0, HAPTIC_AUDIO, HAPTIC_FLASH, HAPTIC_BOTH, HAPTIC_COUNT };
enum { AGC_OFF = 0, AGC_FAST, AGC_MEDIUM, AGC_SLOW, AGC_LONG, AGC_COUNT };
enum { OUT_HP = 0, OUT_SPK, OUT_BOTH };

typedef struct {
    uint32_t freq_hz;
    uint8_t  mode;
    uint8_t  used;
    int16_t  bw_lo, bw_hi;                   /* audio passband, Hz */
} mem_cell_t;

typedef struct {
    /* receiver */
    uint32_t freq_hz;
    uint8_t  mode;                           /* DM_* */
    uint8_t  step_i;                         /* index into ui_steps[UI_NSTEPS] */
    uint8_t  volume;                         /* 0..63 codec */
    uint8_t  out;                            /* OUT_* */
    int16_t  bw_lo[DM_COUNT], bw_hi[DM_COUNT];
    /* HARD menu */
    uint8_t  enc1_rev, enc2_rev;
    uint8_t  vbat_low;                       /* Vbat control: 0 standard, 1 low */
    uint8_t  ant_hiz;                        /* SW antenna 0 = 50 ohm, 1 = Hi-Z (optional board) */
    uint8_t  preamp;
    uint8_t  att_db;                         /* 0..30 */
    uint8_t  rf_gain;                        /* MSI001 IF gain 0..59 (manual: RF GAIN), 60 = AGC (dsp/rf_agc.c) */
    uint8_t  lna_gr, mix_gr;                 /* lna_gr: 0 off, 1 on, 2 Auto (on 1.8-4.5 MHz) */
    int32_t  fcorr_hz;                       /* F correct, Hz at 100 MHz (scaled with frequency) */
    /* AUDIO menu */
    uint8_t  agc_mode;                       /* AGC_* */
    uint8_t  agc_lim;                        /* max output, % of full scale */
    uint8_t  agc_gain;                       /* max gain dB (manual gain when OFF) */
    uint8_t  nb_on, nb_thresh, nb_config;
    uint8_t  nr_on, nr_thresh;
    uint8_t  sql_on, sql_thresh, asql_on;
    uint8_t  eq_type;                        /* 0 OFF .. 8 VOICE (WFM only) */
    uint8_t  wfm_stereo;
    uint8_t  notch_on; uint16_t notch_hz;
    /* VISUAL menu */
    uint8_t  bright_min, bright_max;         /* % */
    uint8_t  reduce_time, sleep_time;        /* s / min, 0 = off */
    uint8_t  lcd_sleep;
    uint8_t  fft_ave, fft_scale, fft_color;
    uint8_t  pan_percent, wtf_delay, wtf_gain;
    uint8_t  zoom;                           /* 1, 2, 4 */
    /* decoders */
    uint8_t  decoder;                        /* DEC_* */
    int8_t   min_snr;                        /* CW/RTTY trigger, FT8-family floor (dB) */
    uint8_t  rtty_baud_i, rtty_shift_i, rtty_rev;   /* 45.45/50/75/Auto, 85/170/425/450/850/Auto, off/on/Auto */
    char     mycall[12];
    /* BAND memories */
    mem_cell_t mem[SET_NMEM_A];             /* cells 0..49: use settings_mem() */
    /* added after the first records were written: keep new fields at the end */
    uint8_t  usb_audio;            /* 1: USB audio streams at every boot (HARD menu) */
    char     qth[10];              /* home Maidenhead locator (balloon distance/bearing), "" = unset */
    /* AM has two filter presets; tapping the AM tile in AM swaps them. bw_lo/hi[DM_AM]
     * hold the active one, am_alt_lo/hi the other. */
    uint8_t  am_bc;                /* 1: broadcast (wide) preset active, 0: amateur */
    int16_t  am_alt_lo, am_alt_hi; /* edges of the preset not in use */
    uint8_t  am_fixed;             /* 1: the old 0..4500 AM edges have been repaired (load) */
    uint8_t  sonde_type;           /* SONDE_*: the radiosonde the SONDE decoder listens for */
    uint8_t  haptic;               /* HAPTIC_*: feedback for a tap on a button (default off) */
    uint8_t  cw_deep;              /* 1: the CW decoder is CW-DEEP (DeepCW neural model), 0: classic */
    uint8_t  rtty_deep;            /* 1: the RTTY decoder is RTTY-DEEP (tools/rtty_nn neural model), 0: classic */
    uint8_t  dc_show;              /* VISUAL "DC reject": 0 = On (the default; older records hold 0 in this
                                    * byte, which was trailing padding), 1 = Off (the LO hump shown raw) */
    uint8_t  font;                 /* VISUAL "Font": GFX_FONT_* (0 Default, older records; 1 Cooee) */
    uint8_t  invert;               /* 1: the panel shows inverted colours (a long press on MENU toggles) */
    mem_cell_t mem_b[SET_NMEM - SET_NMEM_A];   /* BAND memories 51..64 (older records: unused) */
    uint8_t  nr_type;              /* NR_TYPE_*: 0 Spectral (spectral / LMS, older records), 1 Neural (HamNoise) */
    /* MENU > Touch > Touch calibration: screen = raw * k / 4096 + o per axis (k < 0: the
     * axis is mirrored). Older records hold 0 here (padding, or past their length with the
     * defaults): settings_sanitize makes that 4096 / 0, no correction. */
    int16_t  tc_kx, tc_ox, tc_ky, tc_oy;
    /* 1: step_i indexes the 9-step table (12.5k and 25k added). Older records hold 0
     * (zero padding, or settings_load sets it when their length stops short):
     * settings_sanitize moves their 100k (6) to 8 and sets 1. */
    uint8_t  step_tab;
    /* DSP > Tone > Auto notch: 0 Off, 1 Light (32 taps), 2 Strong (128 taps). Older records hold
     * 0 here (the struct's trailing padding): Off. */
    uint8_t  anf_mode;
    /* MENU > Touch > Touch filter: 0 Off, 1 Low, 2 Mid, 3 High: a touch reaches the UI only after
     * 40 / 60 / 80 ms (ghost touches). Older records stop short: the default, Low. */
    uint8_t  touch_filter;
    /* DSP > AGC > Manual gain: the audio gain with AGC off, dB (-60..+60; it was a fixed +20).
     * man_gain_ok marks it set: the bytes after touch_filter were zero padding in older records,
     * which would read as 0 dB, so settings_load puts +20 back where man_gain_ok is 0. */
    int8_t   man_gain;
    uint8_t  man_gain_ok;
    /* MODE > SAM, tapped again: 0 SAM (both sidebands), 1 SAM-U, 2 SAM-L. Older records hold 0
     * here (the struct's trailing padding): both sidebands, as before. */
    uint8_t  sam_sb;
    /* MENU > Decoders > ISM channel: 0 +-10 kHz (the 32 kHz I/Q), 1 +-20 kHz (default), 2 +-40 kHz
     * (the 160 kHz I/Q, low-passed). ism_bw_ok marks it set: older records hold zeros here, which
     * would read as +-10 kHz, so settings_load puts the default back where ism_bw_ok is 0. */
    uint8_t  ism_bw;
    uint8_t  ism_bw_ok;
    /* the AUDIO / RF button: 1 shows the other scope than the decoder's own (audio with
     * FT8/FT4/WSPR, RF otherwise: the audio scope in any mode). Choosing a decoder sets it
     * back to 0; zero in older records is right. */
    uint8_t  scope_flip;
} settings_t;
#define TC_K_MIN  2867             /* |k|: 0.7 .. 1.4 */
#define TC_K_MAX  5734
#define TC_O_MAX  1000

/* BAND memory cell i (0..SET_NMEM-1), NULL past the end */
mem_cell_t *settings_mem(settings_t *s, unsigned i);
const mem_cell_t *settings_mem_c(const settings_t *s, unsigned i);

#define AM_BC_LO   0                /* broadcast: 6 kHz audio, the widest the 16 kHz chain passes flat */
#define AM_BC_HI   6000
#define AM_HAM_LO  100              /* amateur: 3 kHz audio, 100 Hz low cut */
#define AM_HAM_HI  3000
/* swap the AM presets (in AM mode, from the AM tile) */
void     settings_am_toggle(settings_t *s);
/* AM memory recall: the preset its width belongs to (wider than the amateur preset:
 * broadcast) becomes active, then takes the memory's edges; the other keeps its own */
void     settings_am_recall(settings_t *s, int lo, int hi);

void     settings_defaults(settings_t *s);
/* Fill memory cells first.. with decoder dec's frequency list (app/band_plan.c), USB,
 * the current USB passband; at most 10. Returns the cells written. */
int      settings_mem_page(settings_t *s, unsigned first, int dec);
/* clamp every field to its legal range (after load, and after UI edits) */
void     settings_sanitize(settings_t *s);

/* storage: blob = magic, version, length, CRC32, payload */
typedef bool (*set_read_fn)(uint16_t addr, void *dst, uint32_t n);
typedef bool (*set_write_fn)(uint16_t addr, const void *src, uint32_t n);
typedef enum { SET_LOADED = 0, SET_BLANK, SET_FOREIGN, SET_BAD_CRC, SET_IO_ERROR } set_load_t;
/* Loads into *s (defaults on anything but SET_LOADED). SET_FOREIGN = the area holds
 * data that is not ours: saving is then disabled to protect it. */
set_load_t settings_load(settings_t *s, set_read_fn rd);
bool       settings_save(const settings_t *s, set_write_fn wr, set_read_fn rd);
uint32_t   settings_crc32(const void *p, uint32_t n);
#endif
