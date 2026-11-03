# Malahit-DSP open firmware

Open firmware for the Malahit-DSP1 SDR receiver: keep every stock (1.10d) feature,
add digital-mode decoders (FT8, FT4, WSPR, RTTY, …). See `CLAUDE.md` for orientation,
`docs/ROADMAP.md` for status, `docs/BENCH-BRINGUP.md` to try it on hardware.

**Status: milestone 1 (pre-hardware).** Hardware layer reproduces stock register
setup bit-for-bit (verified by tests/emulation); SSB receive chain and FT8/FT4
decoding verified on the PC with synthetic IQ. Not yet run on a real radio.

```bash
make test     # host tests
make          # firmware -> build/malahit.bin
```
