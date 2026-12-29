"""Compare every RGBA frame of two native Copper Wash drivers without saving the stream."""
import argparse
import csv
from hashlib import sha256
import json
from pathlib import Path
import subprocess
from threading import Timer

from PIL import Image

from drive_compare import CHECKPOINTS, FRAMES, SIZE, compare, picture, require


def hashes(stream, directory):
    # Keep a single readback in memory. OpenGL rows start at the bottom.
    size = SIZE[0] * SIZE[1] * 4
    frames = []
    for frame in range(FRAMES):
        rgba = stream.read(size)
        require(len(rgba) == size, f"Short RGBA stream at frame {frame}")
        if frame in CHECKPOINTS:
            rgb = Image.frombytes("RGBA", SIZE, rgba, "raw", "RGBA", 0, -1).convert("RGB")
            require(rgb == picture(directory / f"frame-{frame}.ppm"),
                    f"Replay differs from checkpoint {frame}")
        frames.append(sha256(rgba).hexdigest())
    require(not stream.read(1), "Unexpected bytes after last frame")
    return frames


def capture(driver, pack, directory):
    driver = driver.resolve()
    binary_hash = sha256(driver.read_bytes()).hexdigest()
    directory.mkdir()
    command = [driver, pack, directory, "--stream-rgba"]
    log = directory / "device.txt"
    with log.open("xb") as messages, subprocess.Popen(
            command, stdout=subprocess.PIPE, stderr=messages) as child:
        watchdog = Timer(120, child.kill)
        watchdog.start()
        try:
            frames = hashes(child.stdout, directory)
            require(child.wait() == 0, f"Renderer failed, see {log}")
        finally:
            watchdog.cancel()
            if child.poll() is None:
                child.kill()
    device = [s for s in log.read_text().splitlines() if s.startswith(("Renderer ", "Wrote "))]
    require(len(device) == 2 and device[0].startswith("Renderer ") and
            device[1].startswith(f"Wrote {FRAMES} frames,"), f"Missing renderer details in {log}")
    require(sha256(driver.read_bytes()).hexdigest() == binary_hash, "Driver changed during replay")
    return dict(device=device, executable_sha256=binary_hash, frame_sha256=frames)


def replay(pack, before, after, out):
    pack_hash = sha256(pack.read_bytes()).hexdigest()
    out.mkdir(parents=True)
    runs = {}
    for name, driver in (("before", before), ("after", after)):
        runs[name] = capture(driver, pack, out / name)
        require(sha256(pack.read_bytes()).hexdigest() == pack_hash, "Drive pack changed")
    a, b = runs["before"], runs["after"]
    require(a["device"] == b["device"], "Renderer, resolution or sample count changed")
    mismatches = [i for i in range(FRAMES) if a["frame_sha256"][i] != b["frame_sha256"][i]]
    report = compare(out / "before", [f"after={out / 'after'}"])
    report.update(pack_sha256=pack_hash, replay=runs, differing_frames=mismatches)
    report["passed"] = report["passed"] and not mismatches
    (out / "replay.json").write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("pack", "before", "after"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--out", required=True, type=Path, help="A new output directory")
    args = parser.parse_args()
    try:
        result = replay(args.pack, args.before, args.after, args.out)
    except (OSError, ValueError, csv.Error) as error:
        parser.error(str(error))
    print(f"{FRAMES} frames, {len(result['differing_frames'])} differing RGBA frames")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
