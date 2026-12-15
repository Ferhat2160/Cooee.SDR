# DeepCW narrow model

`model_en_narrow.bin` holds the weights of DeepCW's single-signal ("narrow", 3-bin) English CW model, used by `decoders/deepcw_net.c`.

- Source: https://github.com/e04/web-deep-cw-decoder at commit 90297025c32b7f9091ae1f6c8b7902e46ac119c1, file `public/models/en_narrow/4C1FFB1B-6F80-4B73-A5D2-6089EAF8E102` (ONNX, sha256 `fc80c4baec72d756af1dbce9b70357a731b0b1a6b8306815bcfc61b6403c46e5`).
- Licence: MIT, (c) 2026 e04. See `LICENSE`.
- Made with `python3 tools/deepcw_export.py <that file> --golden host/deepcw_golden.bin` (numpy only). The script reorders the weights into the layout `deepcw_net.c` reads, and multiplies out the int8 weights of the two conv layers. The matrices (the three Conformer blocks, the input projection and the classifier) are stored as int8 with a float scale per output row. This keeps the firmware well under 1 MB, because the radio's ROM DFU bootloader cannot write flash bank 2. It changes the model's log-probabilities by at most 0.38 on the test input, with no class changes; `host/test_deepcw sweep` gives the same character error rates as float32 weights from -6 to -16 dB. Everything else stays float32.
- Format: `"DCW3"`, u32 body bytes, u32 CRC-32 of the body, then each tensor in order: float32, or for a matrix float32 scales then int8 values padded to 4 bytes (little endian), 242 KB in all. (DCW2, before 2026-12-15, held half floats: 428 KB.) The firmware checks the CRC before the decoder starts.

The training code is not published, so the model can't be retrained here.
