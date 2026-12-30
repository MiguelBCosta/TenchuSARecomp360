#!/usr/bin/env python3
"""Extract PS-X EXEs and full ISO9660 LBA manifest from Tenchu (USA v1.1) .bin."""

import json
import os
import struct
import sys

SECTOR_SIZE = 2352
MODE2_DATA_OFFSET = 24
MODE2_DATA_SIZE = 2048

DEFAULT_BIN = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "Tenchu - Stealth Assassins (USA) (v1.1)",
    "Tenchu - Stealth Assassins (USA) (v1.1).bin",
)
DEFAULT_OUT = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "extracted",
)


def read_sector_data(f, lba: int) -> bytes:
    f.seek(lba * SECTOR_SIZE + MODE2_DATA_OFFSET)
    return f.read(MODE2_DATA_SIZE)


def read_file_bytes(f, lba: int, size: int) -> bytes:
    n_sectors = (size + MODE2_DATA_SIZE - 1) // MODE2_DATA_SIZE
    buf = bytearray()
    for i in range(n_sectors):
        buf.extend(read_sector_data(f, lba + i))
    return bytes(buf[:size])


def parse_iso_dir(f, lba: int, size: int, iso_prefix: str = "\\") -> list:
    data = read_file_bytes(f, lba, size)
    entries = []
    off = 0
    while off < size:
        rec_len = data[off]
        if rec_len == 0:
            next_sec = ((off // MODE2_DATA_SIZE) + 1) * MODE2_DATA_SIZE
            if next_sec >= size:
                break
            off = next_sec
            continue
        rec = data[off : off + rec_len]
        off += rec_len
        f_lba = struct.unpack_from("<I", rec, 2)[0]
        f_size = struct.unpack_from("<I", rec, 10)[0]
        flags = rec[25]
        name_len = rec[32]
        raw_name = rec[33 : 33 + name_len]
        if raw_name in (b"\x00", b"\x01"):
            continue
        name = raw_name.decode("ascii", errors="replace")
        is_dir = bool(flags & 2)
        clean_name = name.split(";")[0]
        iso_path = f"{iso_prefix}{name}" if not is_dir else f"{iso_prefix}{clean_name}\\"
        entries.append(
            {
                "name": clean_name,
                "iso_path": iso_path.upper(),
                "lba": f_lba,
                "size": f_size,
                "is_dir": is_dir,
            }
        )
        if is_dir:
            entries.extend(parse_iso_dir(f, f_lba, f_size, iso_path))
    return entries


def parse_psx_exe_header(data: bytes) -> dict | None:
    if len(data) < 2048 or data[:8] != b"PS-X EXE":
        return None
    pc0, gp0, t_addr, t_size, d_addr, d_size, b_addr, b_size, sp_base, sp_off = (
        struct.unpack_from("<10I", data, 16)
    )
    region = data[76:140].split(b"\x00", 1)[0].decode("ascii", errors="replace").strip()
    return {
        "pc0": pc0,
        "gp0": gp0,
        "text_addr": t_addr,
        "text_size": t_size,
        "data_addr": d_addr,
        "data_size": d_size,
        "bss_addr": b_addr,
        "bss_size": b_size,
        "sp_base": sp_base,
        "sp_off": sp_off,
        "region": region,
    }


def main() -> int:
    bin_path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_BIN
    out_dir = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_OUT
    exe_dir = os.path.join(out_dir, "exe")
    os.makedirs(exe_dir, exist_ok=True)

    with open(bin_path, "rb") as f:
        f.seek(0, os.SEEK_END)
        bin_size = f.tell()
        pvd = read_sector_data(f, 16)
        if pvd[:6] != b"\x01CD001":
            print(f"ERROR: Invalid ISO9660 PVD magic: {pvd[:6]!r}", file=sys.stderr)
            return 1
        root_rec = pvd[156:190]
        root_lba = struct.unpack_from("<I", root_rec, 2)[0]
        root_size = struct.unpack_from("<I", root_rec, 10)[0]

        entries = parse_iso_dir(f, root_lba, root_size, "\\")
        files_out = []
        exes_out = []

        for entry in entries:
            if entry["is_dir"]:
                continue
            item = {
                "iso_path": entry["iso_path"],
                "name": entry["name"],
                "lba": entry["lba"],
                "size": entry["size"],
            }
            # Check for PS-X EXE
            if entry["size"] >= 2048:
                hdr_bytes = read_sector_data(f, entry["lba"])
                hdr = parse_psx_exe_header(hdr_bytes)
                if hdr is not None:
                    full_exe = read_file_bytes(f, entry["lba"], entry["size"])
                    exe_path = os.path.join(exe_dir, entry["name"])
                    with open(exe_path, "wb") as ef:
                        ef.write(full_exe)
                    item["psx_exe"] = hdr
                    exes_out.append(item)
                    print(
                        f"Extracted EXE: {entry['iso_path']:28s} -> {exe_path} "
                        f"(PC0=0x{hdr['pc0']:08X} base=0x{hdr['text_addr']:08X} "
                        f"text=0x{hdr['text_size']:X} size={entry['size']})"
                    )
            files_out.append(item)

        manifest = {
            "bin_path": os.path.basename(bin_path),
            "bin_size": bin_size,
            "total_sectors": bin_size // SECTOR_SIZE,
            "exes": exes_out,
            "files": files_out,
        }
        manifest_path = os.path.join(out_dir, "disc_manifest.json")
        with open(manifest_path, "w", encoding="utf-8") as mf:
            json.dump(manifest, mf, indent=2)
        print(f"Wrote manifest ({len(files_out)} files, {len(exes_out)} EXEs): {manifest_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
