# tools/rtty_nn: RTTY-DEEP, a small neural RTTY decoder

Trains the model behind the radio's RTTY-DEEP decoder (decoders/rttynn_*.c). Everything
is synthetic: rttynn.py makes RTTY audio the way the radio hears it (45.45 Bd, 170 Hz,
stop bits 1-2, keying shapes, diddles, tuning offset and drift, AWGN, flat and Watterson
fading, a carrier or RTTY signal nearby) and the same front end as the C code.

Needs PyTorch with CUDA (`~/venv-ml`). From the repo root:

    ~/venv-ml/bin/python tools/rtty_nn/train.py --out tools/rtty_nn/runs/d48 --d 48 --ff 96 --steps 30000 --seed 2
    ~/venv-ml/bin/python tools/rtty_nn/export.py tools/rtty_nn/runs/d48/best.pt models/rttynn.bin host/rttynn_golden.bin
    ~/venv-ml/bin/python tools/rtty_nn/eval.py tools/rtty_nn/runs/d48/best.pt --n 40 --quant int8 --c

eval.py compares the model with decoders/rtty_rx.c (and with --c, the C port) on the same
8 s test clips; its docstring says how to build the two C runners. A run of 30000 steps
takes about 75 minutes on an RTX 5070.

Results (d48, int8, 10 % character errors, SNR in 2500 Hz, message text only):
AWGN -10.5 dB (rtty_rx -7 dB); CCIR moderate fading -5 dB (rtty_rx +4..+7 dB); poor
fading -6.5 dB (rtty_rx never reaches 10 %). Not yet tried on real signals; band noise
was not in the training data (the radio drops characters under 0.5 probability).
