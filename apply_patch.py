"""Offline installer for the Santolege PS2 preview. Python 3.9+, standard library."""
import hashlib
import sys
from pathlib import Path
from zlib import crc32

ROM = "e7d21880c13953b45b8f8db6b2b6cfa02daa29d35b23799a967e96f21001b020"
PATCH = "eff0aaf9b7772a2feaa7ab386604fe2a234ea105efa4f09620fb0c90b4b88a1f"
ISO = "2142ec0e388f6975429f19d817c5d64acdfb1ab8af86ccd13fd768fb91a6e66f"


def require(ok, message):
    if not ok:
        raise ValueError(message)


def apply(rom, patch):
    require(hashlib.sha256(rom).hexdigest() == ROM, "Expected unmodified USA .z64 (big-endian).")
    require(hashlib.sha256(patch).hexdigest() == PATCH, "Wrong or damaged v0.3.0 patch.")
    require(patch[:4] == b"BPS1", "Missing BPS header.")
    pos = 4

    def number():
        nonlocal pos
        value, scale = 0, 1
        while True:
            byte = patch[pos]
            pos += 1
            value += (byte & 127) * scale
            if byte & 128:
                return value
            scale <<= 7
            value += scale

    # This exact release uses one TargetRead followed by one SourceCopy.
    require(number() == len(rom), "Wrong source size.")
    size = number()
    require(number() == 0, "Unexpected metadata.")
    action = number()
    require(action & 3 == 1, "Expected TargetRead.")
    end = pos + (action >> 2) + 1
    prefix = patch[pos:end]
    pos = end
    require(number() == ((len(rom) - 1) << 2 | 2) and number() == 0, "Expected SourceCopy.")
    result = prefix + rom
    require(len(result) == size and pos + 12 == len(patch), "Invalid size.")
    for data in (rom, result, patch[:-4]):
        require(crc32(data) == int.from_bytes(patch[pos:pos+4], "little"), "BPS CRC mismatch.")
        pos += 4
    require(hashlib.sha256(result).hexdigest() == ISO, "ISO verification failed.")
    return result


def main():
    folder = Path(__file__).resolve().parent
    src = Path(sys.argv[1]) if len(sys.argv) > 1 else folder / "starcraft64.z64"
    dst = Path(sys.argv[2]) if len(sys.argv) > 2 else folder / "StarCraft64_PS2.iso"
    if dst.exists():
        raise FileExistsError(f"Refusing to overwrite {dst}. Move it or choose another output.")
    require(src.stat().st_size == 33554432, "Expected a 32 MiB N64 ROM.")
    result = apply(src.read_bytes(), (folder / "StarCraft64PS2-v0.3.0.bps").read_bytes())
    with dst.open("xb") as out:
        out.write(result)
    require(hashlib.sha256(dst.read_bytes()).hexdigest() == ISO, "Disk verification failed.")
    print(f"Verified ISO: {dst}\nSHA-256: {ISO}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as exc:
        sys.exit(f"Installation failed: {exc}")
