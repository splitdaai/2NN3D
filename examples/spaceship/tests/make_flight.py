"""Generate the first-gate replay in version 1 input format."""
from pathlib import Path
import struct

ticks = 180
# Thrust, boost, turn, lift, camera toggle, wind gust.
with Path(__file__).with_name("flight.nnrp").open("wb") as out:
    out.write(struct.pack("<4sIfII", b"NNRP", 1, 1 / 120, 6, ticks))
    for tick in range(ticks):
        # Hold boost through the first gate, then turn and climb towards the next.
        boost = 1.0 if tick < 144 else 0.0
        turn = -0.6 if tick >= 144 else 0.0
        lift = 0.4 if tick >= 144 else 0.0
        pressed = {48: 1 << 4, 96: 1 << 5}.get(tick, 0)
        out.write(struct.pack("<I8f", pressed, 0, 0, 1, boost, turn, lift, 0, 0))
