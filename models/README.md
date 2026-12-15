# models/

Weights of neural models we trained ourselves (third-party models are in third_party/).

- **rttynn.bin**: RTTY-DEEP (decoders/rttynn_net.c). Made by tools/rtty_nn: trained with
  `train.py --d 48 --ff 96 --steps 30000 --seed 2` (122K weights, step 28000 kept), then
  `export.py runs/d48/best.pt models/rttynn.bin host/rttynn_golden.bin`. Format "RNN1":
  see export.py. Matrices int8 with a scale per row; 148 KB.
