#!/usr/bin/env bash
# The radio's live I/Q as the antenna of the CooeeHF desktop simulator.
#
#   tools/iq_to_cooeehf.sh [--dial HZ] [simulator options]     e.g. --scale 2, --headless --script s.txt
#
# Needs USB audio on in the radio (MENU > System > USB audio, at the next power-on; or the
# console's `usbaudio` for one boot) and a built simulator: COOEEHF (default ~/git/CooeeHF)
# /firmware/cooeehf/build/desktop/cooeehf_desktop (its tools/desktop_sim.sh builds it).
#
# The radio's I/Q (160 kHz, L = Q, R = I) goes through tools/iq_bridge.c (to 192 kHz, I first)
# into `cooeehf_desktop --iq - --iq-freq F`, where F is the radio's I/Q centre: the dial 12 kHz
# above the tuner LO (WFM: at the LO). The dial is read from the radio's CAT port (FA;) unless
# --dial is given. The simulator can then tune anywhere, but it hears only the radio's 160 kHz
# around F; retune the radio itself and restart this to move. The simulator's own band is
# switched off (tools' band_live.cfg: no stations, -150 dBm noise) and its data go to
# ~/.cooeehf-sim-live, so its usual settings are left alone.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
cooeehf=${COOEEHF:-$HOME/git/CooeeHF}
sim=$cooeehf/firmware/cooeehf/build/desktop/cooeehf_desktop
work=${XDG_CACHE_HOME:-$HOME/.cache}/cooee-iq
mkdir -p "$work"

[ -x "$sim" ] || { echo "iq_to_cooeehf: no simulator at $sim (run CooeeHF's tools/desktop_sim.sh once)"; exit 1; }
if [ ! -x "$work/iq_bridge" ] || [ "$here/iq_bridge.c" -nt "$work/iq_bridge" ]; then
  cc -O2 -o "$work/iq_bridge" "$here/iq_bridge.c" -lm
fi
card=$(awk '/: USB-Audio - SDR/ {print $1; exit}' /proc/asound/cards)
[ -n "$card" ] || { echo "iq_to_cooeehf: the radio's USB audio is not there (MENU > System > USB audio, or the console's usbaudio)"; exit 1; }

dial=""
if [ "${1:-}" = --dial ]; then dial=$2; shift 2; fi
if [ -z "$dial" ]; then
  cat_port=$(ls /dev/serial/by-id/*Cooee_SDR*-if02 2>/dev/null | head -1)
  [ -n "$cat_port" ] || { echo "iq_to_cooeehf: no CAT port; give --dial HZ"; exit 1; }
  dial=$(python3 -I - "$cat_port" <<'EOF'
import os, sys, termios, time
fd = os.open(sys.argv[1], os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
a = termios.tcgetattr(fd); a[3] &= ~(termios.ICANON | termios.ECHO); termios.tcsetattr(fd, termios.TCSANOW, a)
termios.tcflush(fd, termios.TCIOFLUSH)
os.write(fd, b'FA;')
buf, t0 = b'', time.time()
while time.time() - t0 < 1.0 and b';' not in buf:
    try: buf += os.read(fd, 64)
    except BlockingIOError: time.sleep(0.02)
os.close(fd)
s = buf.decode(errors='ignore')
i = s.find('FA')
print(int(s[i + 2:s.index(';', i)]) if i >= 0 else '')
EOF
)
  [ -n "$dial" ] || { echo "iq_to_cooeehf: no answer to FA; from $cat_port; give --dial HZ"; exit 1; }
fi
shift_hz=${IQ_SHIFT_HZ:-12000}            # the radio's IF shift (0 in WFM)
centre=$((dial - shift_hz))
cat > "$work/band_live.cfg" <<'EOF'
# live I/Q from the radio: no simulated stations, next to no simulated noise
[all]
noise = -150
qrn = 0
responder = off
EOF
echo "iq_to_cooeehf: radio dial $dial Hz, I/Q centre $centre Hz (card $card)"
arecord -q -D "hw:$card,1" -f S16_LE -r 160000 -c 2 -t raw --buffer-time=500000 \
  | "$work/iq_bridge" \
  | "$sim" --iq - --iq-freq "$centre" --band "$work/band_live.cfg" --data "$HOME/.cooeehf-sim-live" --no-responder "$@"
