#!/usr/bin/env python3
"""Turn your own disc image into a folder of files the runtime can play from.

    python tools/extract_folder.py <game.bin> <out-folder> [--verify]

The folder holds the disc's files plus disc.toc, which says which sectors each one
covers, so the game keeps addressing the disc by sector as it always did.

  * Ordinary files are stored as their plain contents (2048 bytes per sector).
  * Streaming files (video, XA audio) keep whole 2352-byte sectors: the player
    needs the sector sub-headers.
  * Sectors outside any file (ISO9660 tables, boot area) go to system.sec.
"""

import argparse
import os
import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from extract_disc import parse_iso_dir, read_sector_data  # noqa: E402

RAW = 2352
DATA = 2048
SYNC = b"\x00" + b"\xff" * 10 + b"\x00"


def bcd(v):
    return ((v // 10) << 4) | (v % 10)


def synth(lba, payload, last):
    """A mode 2 form 1 data sector as the runtime rebuilds it (EDC/ECC left zero)."""
    t = lba + 150
    head = bytes((bcd(t // 4500), bcd(t // 75 % 60), bcd(t % 75), 2))
    sub = bytes((0, 0, 0x89 if last else 0x08, 0)) * 2
    return (SYNC + head + sub + payload.ljust(DATA, b"\0")).ljust(RAW, b"\0")


def plain(sector):
    """True for an ordinary data sector: form 1, no file/channel, not audio/video/real time."""
    file_no, channel, submode = sector[16], sector[17], sector[18]
    return file_no == 0 and channel == 0 and not submode & (0x20 | 0x40 | 0x04 | 0x02)


def extract(bin_path, out_dir, verify=False, log=print):
    out = pathlib.Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    total = os.path.getsize(bin_path) // RAW
    extents = []  # (lba, sectors, kind, name)

    with open(bin_path, "rb") as f:
        pvd = read_sector_data(f, 16)
        if pvd[:6] != b"\x01CD001":
            raise ValueError("not a PlayStation disc image (expected a 2352-byte/sector .bin)")
        root = pvd[156:190]
        entries = parse_iso_dir(f, struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0], "\\")

        used = bytearray(total)
        for e in sorted((e for e in entries if not e["is_dir"]), key=lambda e: e["lba"]):
            lba, size = e["lba"], e["size"]
            count = min((size + DATA - 1) // DATA, total - lba)
            if count <= 0 or any(used[lba:lba + count]):
                continue  # empty, past the end of the track, or an alias of another file
            f.seek(lba * RAW)
            blob = f.read(count * RAW)
            streaming = any(not plain(blob[i:i + RAW]) for i in range(0, len(blob), RAW))
            rel = e["iso_path"].strip("\\").split(";")[0].replace("\\", "/")
            target = out / "files" / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            with open(target, "wb") as dst:
                if streaming:
                    dst.write(blob)
                else:
                    data = b"".join(blob[i + 24:i + 24 + DATA] for i in range(0, len(blob), RAW))
                    dst.write(data[:size])
            used[lba:lba + count] = b"\x01" * count
            extents.append((lba, count, "R" if streaming else "D", "files/" + rel))
            log("  %-4s %6d sectors  %s" % ("XA" if streaming else "data", count, rel))

        # everything else that is not blank goes into one raw file
        offset = 0
        with open(out / "system.sec", "wb") as dst:
            lba = 0
            run_start = None
            while lba <= total:
                keep = False
                if lba < total and not used[lba]:
                    f.seek(lba * RAW)
                    sector = f.read(RAW)
                    keep = any(sector[24:24 + DATA])
                if keep:
                    if run_start is None:
                        run_start = lba
                    dst.write(sector)
                elif run_start is not None:
                    extents.append((run_start, lba - run_start, "S", "system.sec:%d" % offset))
                    offset += lba - run_start
                    run_start = None
                lba += 1

        extents.sort()
        with open(out / "disc.toc", "w", encoding="utf-8", newline="\n") as toc:
            toc.write("TENCHU-DISC 1 %d\n" % total)
            for lba, count, kind, name in extents:
                path, _, start = name.partition(":")
                toc.write("%d %d %s %d %s\n" % (lba, count, kind, int(start or 0), path))

        if verify:
            check(f, out, extents, total, log)
    return len(extents)


def check(f, out, extents, total, log):
    """Compare what the folder reproduces with the disc, over the bytes the game can see."""
    handles, bad, covered = {}, 0, 0
    for lba, count, kind, name in extents:
        path, _, start = name.partition(":")
        src = handles.setdefault(path, open(out / path, "rb"))
        for i in range(count):
            f.seek((lba + i) * RAW)
            original = f.read(RAW)
            if kind == "D":
                src.seek(i * DATA)
                rebuilt = synth(lba + i, src.read(DATA), i == count - 1)
                same = rebuilt[24:24 + DATA] == original[24:24 + DATA]
            else:
                src.seek((int(start or 0) + i) * RAW)
                same = src.read(RAW) == original
            bad += not same
            covered += 1
    for handle in handles.values():
        handle.close()
    log("verified %d of %d sectors (the rest are blank), %d differ" % (covered, total, bad))
    if bad:
        raise ValueError("the extracted folder does not match the disc")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("bin")
    ap.add_argument("out")
    ap.add_argument("--verify", action="store_true", help="compare every sector with the disc")
    args = ap.parse_args()
    extract(args.bin, args.out, args.verify)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
