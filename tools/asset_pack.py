"""Write a bounded NN3DPK01 shard with the Python standard library."""

import struct

KEY_BYTES = 64
MAX_ENTRIES = 256
MAX_ENTRY_BYTES = 16 * 1024 * 1024
MAX_PACK_BYTES = 64 * 1024 * 1024
HEADER = struct.Struct("<8sI")
ENTRY = struct.Struct(f"<{KEY_BYTES}sII")


def write_pack(path, entries):
    """Write a deterministic shard from a mapping of ASCII keys to encoded bytes."""
    if not 0 < len(entries) <= MAX_ENTRIES:
        raise ValueError("asset pack entry count outside supported bounds")
    offset = HEADER.size + ENTRY.size * len(entries)
    records = []
    payloads = []
    for key, data in sorted(entries.items()):
        encoded = key.encode("ascii")
        if not 0 < len(encoded) < KEY_BYTES or any(not 33 <= byte <= 126 for byte in encoded):
            raise ValueError(f"invalid asset pack key {key!r}")
        if not 0 < len(data) <= MAX_ENTRY_BYTES or offset + len(data) > MAX_PACK_BYTES:
            raise ValueError(f"asset pack size limit exceeded at {key!r}")
        records.append(ENTRY.pack(encoded, offset, len(data)))
        payloads.append(data)
        offset += len(data)
    with path.open("wb") as file:
        file.write(HEADER.pack(b"NN3DPK01", len(entries)))
        file.writelines(records)
        file.writelines(payloads)
