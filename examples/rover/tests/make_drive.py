"""Generate the truck's 300-tick drive in version 1 replay format."""
from pathlib import Path
import struct

ticks = 300
actions = 3  # Throttle, steering, brake.
with Path(__file__).with_name("drive.nnrp").open("wb") as out:
    out.write(struct.pack("<4sIfII", b"NNRP", 1, 1 / 60, actions, ticks))
    for tick in range(ticks):
        # Push the crate, steer right and back left, then coast and brake.
        throttle = 1.0 if tick < 200 else 0.0
        steering = 0.7 if 80 <= tick < 110 else -0.6 if 110 <= tick < 155 else 0.0
        brake = 1.0 if tick >= 220 else 0.0
        out.write(struct.pack("<I5f", 0, 0, 0, throttle, steering, brake))
