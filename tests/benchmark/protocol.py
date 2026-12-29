"""Shared order and identity for the browser runner and acceptance checks."""
from hashlib import sha256


def order(engines, repeat, scene_index):
    """Balance position and all twelve ordered neighbour pairs in four rounds."""
    if len(engines) != 4:
        raise ValueError("This schedule requires four renderers")
    return tuple(engines[(i + repeat + scene_index) % 4] for i in (0, 1, 3, 2))


def receipt(raw, data):
    cfg = data["config"]
    return dict(results_sha256=sha256(raw).hexdigest(), comparison="exact-rgba",
                paced=cfg["pacing"],
                frames={name: cfg["groups"] * cfg["batch"] + cfg["pacing"] for name in cfg["scenes"]})
