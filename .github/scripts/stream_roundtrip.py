#!/usr/bin/env python3
import argparse
import hashlib
import random
import subprocess
import tempfile
from pathlib import Path


MIB = 1024 * 1024
SAMPLE_SIZE = 4 * MIB
CHUNK_SIZE = 256 * 1024
TAIL_SAMPLE_SIZE = MIB + 257
SMALL_BLOCK_SIZE = 64 * 1024

ENTROPY_IDS = {"NONE": 0, "HUFFMAN": 1, "FPAQ": 2, "ANS0": 5, "CM": 6, "TPAQ": 7, "TPAQX": 9}
TRANSFORM_IDS = {
    "NONE": 0, "BWT": 1, "LZ": 3, "RLT": 5, "ZRLT": 6, "RANK": 8, "EXE": 9,
    "TEXT": 10, "ROLZ": 11, "SRT": 13, "LZP": 14, "MM": 15, "LZX": 16, "UTF": 17,
    "PACK": 18, "DNA": 19, "LZF": 20, "FRZRLT": 22,
}
PRESETS_V8 = (
    ("NONE", "NONE"),
    ("NONE", "LZF"),
    ("HUFFMAN", "DNA+LZ"),
    ("HUFFMAN", "TEXT+UTF+PACK+MM+LZX"),
    ("NONE", "TEXT+UTF+EXE+PACK+MM+ROLZ"),
    ("ANS0", "LZP+TEXT+UTF+BWT+FRZRLT"),
    ("FPAQ", "LZP+TEXT+UTF+BWT+SRT+ZRLT"),
    ("CM", "LZP+TEXT+UTF+BWT+LZP"),
    ("TPAQ", "EXE+RLT+TEXT+UTF+DNA"),
    ("TPAQX", "EXE+RLT+TEXT+UTF+DNA"),
)
PRESET_OVERRIDES_V7 = {
    1: ("NONE", "LZX"),
    5: ("ANS0", "TEXT+UTF+BWT+RANK+ZRLT"),
    6: ("FPAQ", "TEXT+UTF+BWT+SRT+ZRLT"),
}


def sha256(path):
    digest = hashlib.sha256()

    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)

    return digest.hexdigest()


def write_random(path):
    rng = random.Random(0x4B414E5A49)
    remaining = SAMPLE_SIZE

    with path.open("wb") as target:
        while remaining > 0:
            size = min(CHUNK_SIZE, remaining)
            target.write(bytes(rng.getrandbits(8) for _ in range(size)))
            remaining -= size


def write_structured(path):
    line = (
        b"kanzi stream transform check 0123456789 "
        b"abcdefghijklmnopqrstuvwxyz repeated fields ROLZ RANK SRT "
        + b"A" * 96
        + b"\n"
    )
    chunk = (line * ((CHUNK_SIZE // len(line)) + 1))[:CHUNK_SIZE]
    remaining = SAMPLE_SIZE

    with path.open("wb") as target:
        while remaining > 0:
            target.write(chunk[: min(CHUNK_SIZE, remaining)])
            remaining -= CHUNK_SIZE


def write_mixed(path, sample_size=SAMPLE_SIZE, chunk_size=CHUNK_SIZE):
    rng = random.Random(0x53545245414D)

    with path.open("wb") as target:
        for block, start in enumerate(range(0, sample_size, chunk_size)):
            size = min(chunk_size, sample_size - start)
            mode = block % 4

            if mode == 0:
                data = bytes((idx + block) & 255 for idx in range(size))
            elif mode == 1:
                data = bytes(65 + (((idx // 257) + block) % 26) for idx in range(size))
            elif mode == 2:
                data = bytes(rng.getrandbits(8) for _ in range(size))
            else:
                data = b"\0" * size

            target.write(data)


def run(command):
    print("+ " + " ".join(str(part) for part in command), flush=True)
    subprocess.run(command, check=True)


def check_header(archive, level, block_size):
    # The first 119 bits hold magic, version, checksum width, entropy,
    # the eight six-bit transform IDs, and the block size in 16-byte units.
    with archive.open("rb") as stream:
        header = stream.read(15)

    if len(header) != 15 or header[:4] != b"KANZ":
        raise SystemExit(f"{archive.name}: missing Kanzi header")

    version = header[4] >> 4

    if version not in (7, 8):
        raise SystemExit(f"{archive.name}: unexpected bitstream version {version}")

    entropy, transforms = PRESETS_V8[level]

    if version == 7:
        entropy, transforms = PRESET_OVERRIDES_V7.get(level, (entropy, transforms))

    transform_field = 0

    for slot, name in enumerate(transforms.split("+")):
        transform_field |= TRANSFORM_IDS[name] << (42 - 6 * slot)

    fields = int.from_bytes(header[4:], "big")
    actual_entropy = (fields >> 77) & 0x1F
    actual_transforms = (fields >> 29) & ((1 << 48) - 1)
    actual_block_size = ((fields >> 1) & ((1 << 28) - 1)) << 4

    if (actual_entropy, actual_transforms, actual_block_size) != (
        ENTROPY_IDS[entropy], transform_field, block_size
    ):
        raise SystemExit(
            f"{archive.name}: expected {entropy} ({ENTROPY_IDS[entropy]}) / {transforms} "
            f"({transform_field:012x}) / {block_size} bytes, got entropy ID {actual_entropy}, "
            f"transform IDs {actual_transforms:012x}, block size {actual_block_size} bytes"
        )


def round_trip(kanzi, root, source, source_hash, level, block_option, block_size, jobs=1):
    label = f"{source.stem}-l{level}-{block_option or 'default'}-j{jobs}"
    compressed = root / f"{label}.knz"
    decoded = root / f"{label}.out"
    command = [
        str(kanzi), "-c", "-i", str(source), "-o", str(compressed),
        "-f", "-l", str(level), "-x32", "-j", str(jobs), "-v", "1",
    ]

    if block_option is not None:
        command += ["-b", block_option]

    run(command)
    check_header(compressed, level, block_size)
    run([str(kanzi), "-d", "-i", str(compressed), "-o", str(decoded), "-f", "-j", str(jobs), "-v", "1"])

    if sha256(decoded) != source_hash:
        raise SystemExit(f"{label}: SHA-256 mismatch")

    print(f"{label}: {source.stat().st_size} => {compressed.stat().st_size}, SHA-256 match", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("kanzi", type=Path)
    args = parser.parse_args()

    kanzi = args.kanzi.resolve()

    if not kanzi.is_file():
        raise SystemExit(f"Missing Kanzi executable: {kanzi}")

    with tempfile.TemporaryDirectory(prefix="kanzi-stream-") as tmp_dir:
        root = Path(tmp_dir)
        samples = {
            "random": root / "random-4m.bin",
            "structured": root / "structured-4m.txt",
            "mixed": root / "mixed-4m.bin",
        }
        writers = {
            "random": write_random,
            "structured": write_structured,
            "mixed": write_mixed,
        }

        for name, writer in writers.items():
            writer(samples[name])

        for name, source in samples.items():
            source_hash = sha256(source)

            if name == "mixed":
                mixed_hash = source_hash

            for level in range(10):
                round_trip(kanzi, root, source, source_hash, level, "1m", MIB)

        tail_sample = root / "mixed-short-tail.bin"
        write_mixed(tail_sample, TAIL_SAMPLE_SIZE, SMALL_BLOCK_SIZE)
        tail_hash = sha256(tail_sample)

        for level in range(10):
            round_trip(kanzi, root, tail_sample, tail_hash, level, "64k", SMALL_BLOCK_SIZE)

        for level, block_size in ((3, 4 * MIB), (6, 8 * MIB), (8, 16 * MIB), (9, 32 * MIB)):
            round_trip(kanzi, root, tail_sample, tail_hash, level, None, block_size)

        jobs = 4
        auto_block_size = ((TAIL_SAMPLE_SIZE // jobs) + 63) & ~63
        round_trip(kanzi, root, tail_sample, tail_hash, 5, "auto", auto_block_size, jobs)
        round_trip(kanzi, root, tail_sample, tail_hash, 6, "64k", SMALL_BLOCK_SIZE, jobs)
        round_trip(kanzi, root, samples["mixed"], mixed_hash, 2, "4k", 4096, jobs)


if __name__ == "__main__":
    main()
