"""Lightweight stdlib-only reader for Tenchu PS1 DATA.VOL (AFS_VOL_200) and PS1 TIM images."""
import os
import struct

_REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN = os.environ.get(
    "TENCHU_BIN",
    os.path.join(
        _REPO_ROOT,
        "Tenchu - Stealth Assassins (USA) (v1.1)",
        "Tenchu - Stealth Assassins (USA) (v1.1).bin",
    ),
)

VOL_LBA = 145
VOL_TABLE_OFFSET = 31695112
VOL_TABLE_ENTRIES = 545
VOL_ENTRY_SIZE = 36


class _VolReader:
    def __init__(self, bin_path=DEFAULT_BIN):
        self.bin_path = bin_path
        self._f = open(bin_path, "rb")
        self.entries = self._load_entries()

    def _read_slice(self, lba, byte_off, length):
        out = bytearray()
        pos = byte_off
        end = byte_off + length
        while pos < end:
            sec = lba + pos // 2048
            off = pos % 2048
            self._f.seek(sec * 2352 + 24 + off)
            n = min(2048 - off, end - pos)
            out.extend(self._f.read(n))
            pos += n
        return bytes(out)

    def _load_entries(self):
        tbl = self._read_slice(VOL_LBA, VOL_TABLE_OFFSET, VOL_TABLE_ENTRIES * VOL_ENTRY_SIZE)
        entries = {}
        for i in range(VOL_TABLE_ENTRIES):
            e = tbl[i * VOL_ENTRY_SIZE : (i + 1) * VOL_ENTRY_SIZE]
            if e[:2] != b"IX":
                continue
            off = struct.unpack_from(">I", e, 4)[0]
            sz = struct.unpack_from(">I", e, 8)[0]
            nm = e[16:36].split(b"\x00")[0].decode("ascii", "ignore")
            entries[nm] = (off, sz)
        return entries

    def read_vol(self, byte_off, length):
        return self._read_slice(VOL_LBA, byte_off, length)


_reader = None


def set_bin_path(path):
    """Select a custom Tenchu .bin path (must be called before first read)."""
    global _reader, DEFAULT_BIN
    if _reader is not None:
        try:
            _reader._f.close()
        except Exception:
            pass
        _reader = None
    DEFAULT_BIN = path


def available():
    return os.path.isfile(DEFAULT_BIN)


def _get_reader():
    global _reader
    if _reader is None:
        _reader = _VolReader(DEFAULT_BIN)
    return _reader


def read_vol(byte_off, length):
    return _get_reader().read_vol(byte_off, length)


class _EntriesProxy:
    def __getitem__(self, k):
        return _get_reader().entries[k]

    def __contains__(self, k):
        return k in _get_reader().entries

    def items(self):
        return _get_reader().entries.items()

    def keys(self):
        return _get_reader().entries.keys()


entries = _EntriesProxy()


def decode_tim(data, pos=0):
    """Decode a PS1 TIM image to (w, h, ix, iy, bpp, rgba_bytes)."""
    magic, flags = struct.unpack_from("<II", data, pos)
    if magic != 0x10:
        return None
    bpp = flags & 7
    has_clut = (flags >> 3) & 1
    p = pos + 8
    clut = []
    cx = cy = cw = ch = 0
    if has_clut:
        clen, cx, cy, cw, ch = struct.unpack_from("<IHHHH", data, p)
        for k in range(cw * ch):
            v = struct.unpack_from("<H", data, p + 12 + k * 2)[0]
            r = (v & 31) << 3
            g = ((v >> 5) & 31) << 3
            b = ((v >> 10) & 31) << 3
            clut.append((r, g, b, 0 if v == 0 else 255))
        p += clen
    ilen, ix, iy, iw, ih = struct.unpack_from("<IHHHH", data, p)
    pix = p + 12
    w = iw * (4 if bpp == 0 else 2 if bpp == 1 else 1)
    h = ih
    rgba = bytearray(w * h * 4)
    for y in range(h):
        for x in range(w):
            o = (y * w + x) * 4
            if bpp == 0:
                byte = data[pix + y * (iw * 2) + (x >> 1)]
                idx = (byte & 0xF) if (x & 1) == 0 else (byte >> 4)
                r, g, b, a = clut[idx] if idx < len(clut) else (0, 0, 0, 0)
            elif bpp == 1:
                idx = data[pix + y * (iw * 2) + x]
                r, g, b, a = clut[idx] if idx < len(clut) else (0, 0, 0, 0)
            else:
                v = struct.unpack_from("<H", data, pix + (y * iw + x) * 2)[0]
                r = (v & 31) << 3
                g = ((v >> 5) & 31) << 3
                b = ((v >> 10) & 31) << 3
                a = 0 if v == 0 else 255
            rgba[o : o + 4] = bytes((r, g, b, a))
    return w, h, ix, iy, bpp, bytes(rgba)
