"""Read-only access to a MODE2/2352 CD image (raw .bin) and its ISO9660 tree."""
import sys
from collections import Counter, namedtuple

from . import SECTOR_RAW

SYNC = b"\x00" + b"\xff" * 10 + b"\x00"
SectorInfo = namedtuple("SectorInfo", "lba msf mode file channel submode coding form")
IsoEntry = namedtuple("IsoEntry", "path name lba size is_dir")

_CHUNK_SECTORS = 512


def _bcd(b):
    return (b >> 4) * 10 + (b & 0x0F)


class Disc:
    def __init__(self, path):
        self._f = open(path, "rb")
        self._f.seek(0, 2)
        size = self._f.tell()
        if size % SECTOR_RAW:
            raise ValueError("image size %d is not a multiple of %d" % (size, SECTOR_RAW))
        self.num_sectors = size // SECTOR_RAW

    def close(self):
        self._f.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    # --- raw sector access -------------------------------------------------
    def read_raw(self, lba) -> bytes:
        if not 0 <= lba < self.num_sectors:
            raise ValueError("LBA %d out of range" % lba)
        self._f.seek(lba * SECTOR_RAW)
        return self._f.read(SECTOR_RAW)

    @staticmethod
    def _info(lba, raw) -> SectorInfo:
        # Header: 12..14 = BCD MSF, 15 = mode. Subheader at 16: file, channel,
        # submode, coding; submode bit 5 (0x20) marks Form2.
        msf = tuple(_bcd(b) for b in raw[12:15])
        mode = raw[15] if raw[:12] == SYNC else -1
        if mode == 2:
            file, channel, submode, coding = raw[16:20]
            form = 2 if submode & 0x20 else 1
        else:
            file = channel = submode = coding = 0
            form = 1
        return SectorInfo(lba, msf, mode, file, channel, submode, coding, form)

    def sector_info(self, lba) -> SectorInfo:
        return self._info(lba, self.read_raw(lba))

    def read_user(self, lba) -> bytes:
        raw = self.read_raw(lba)
        form = self._info(lba, raw).form
        return raw[24:24 + (2324 if form == 2 else 2048)]

    def read_form1(self, lba, count=1) -> bytes:
        out = []
        for i in range(lba, lba + count):
            raw = self.read_raw(i)
            if self._info(i, raw).form != 1:
                raise ValueError("sector %d is Form2, not Form1" % i)
            out.append(raw[24:24 + 2048])
        return b"".join(out)

    # --- whole-disc scan ---------------------------------------------------
    def scan(self):
        """Return (modes, forms): per-sector bytearrays read in large chunks.

        modes holds the header mode byte (255 = no sync); forms holds 1 or 2.
        """
        modes = bytearray(self.num_sectors)
        forms = bytearray(self.num_sectors)
        self._f.seek(0)
        lba = 0
        while lba < self.num_sectors:
            n = min(_CHUNK_SECTORS, self.num_sectors - lba)
            buf = self._f.read(n * SECTOR_RAW)
            for i in range(n):
                base = i * SECTOR_RAW
                if buf[base:base + 12] != SYNC:
                    modes[lba + i] = 255
                    forms[lba + i] = 1
                    continue
                m = buf[base + 15]
                modes[lba + i] = m
                forms[lba + i] = 2 if (m == 2 and buf[base + 18] & 0x20) else 1
            lba += n
        return modes, forms

    # --- ISO9660 -----------------------------------------------------------
    def _parse_dir(self, parent, lba, size):
        data = self.read_form1(lba, (size + 2047) // 2048)[:size]
        entries = []
        pos = 0
        while pos < len(data):
            rlen = data[pos]
            if rlen == 0:  # records never straddle sectors; pad to next one
                pos = (pos // 2048 + 1) * 2048
                continue
            rec = data[pos:pos + rlen]
            pos += rlen
            elba = int.from_bytes(rec[2:6], "little")
            esize = int.from_bytes(rec[10:14], "little")
            is_dir = bool(rec[25] & 2)
            nlen = rec[32]
            raw_name = rec[33:33 + nlen]
            if raw_name in (b"\x00", b"\x01"):
                continue
            name = raw_name.decode("ascii", "replace")
            if not is_dir and ";" in name:
                name = name.rsplit(";", 1)[0]
            path = parent.rstrip("/") + "/" + name
            entries.append(IsoEntry(path, name, elba, esize, is_dir))
        return entries

    def _root_record(self):
        pvd = self.read_form1(16)
        if pvd[1:6] != b"CD001":
            raise ValueError("no ISO9660 primary volume descriptor at LBA 16")
        rec = pvd[156:190]
        return int.from_bytes(rec[2:6], "little"), int.from_bytes(rec[10:14], "little")

    def iso_root(self):
        lba, size = self._root_record()
        return self._parse_dir("/", lba, size)

    def iso_walk(self):
        out = []
        stack = list(reversed(self.iso_root()))
        while stack:
            e = stack.pop()
            out.append(e)
            if e.is_dir:
                stack.extend(reversed(self._parse_dir(e.path, e.lba, e.size)))
        return out

    def iso_find(self, name) -> IsoEntry:
        want = name.rsplit(";", 1)[0].lstrip("/").lower()
        for e in self.iso_walk():
            if e.path.lstrip("/").lower() == want or e.name.lower() == want:
                return e
        raise FileNotFoundError(name)

    def read_file(self, entry_or_name) -> bytes:
        e = entry_or_name if isinstance(entry_or_name, IsoEntry) else self.iso_find(entry_or_name)
        return self.read_form1(e.lba, (e.size + 2047) // 2048)[:e.size]


def _runs(forms, value):
    """Contiguous (start, length) runs of sectors whose form == value."""
    runs, start = [], None
    for lba, f in enumerate(forms):
        if f == value and start is None:
            start = lba
        elif f != value and start is not None:
            runs.append((start, lba - start))
            start = None
    if start is not None:
        runs.append((start, len(forms) - start))
    return runs


def main(argv):
    if len(argv) != 2:
        print("usage: python -m tof.disc <bin>")
        return 2
    with Disc(argv[1]) as d:
        print("sectors: %d" % d.num_sectors)
        print("ISO9660 files:")
        for e in d.iso_walk():
            print("  %-20s LBA %-7d size %-9d%s" % (e.path, e.lba, e.size, " <dir>" if e.is_dir else ""))
        modes, forms = d.scan()
        fc = Counter(forms)
        print("Form1 sectors: %d" % fc[1])
        print("Form2 sectors: %d" % fc[2])
        print("mode counts: %s" % dict(sorted(Counter(modes).items())))
        runs = _runs(forms, 2)
        print("Form2 runs: %d total (first %d shown)" % (len(runs), min(30, len(runs))))
        for start, n in runs[:30]:
            print("  LBA %d..%d (%d sectors)" % (start, start + n - 1, n))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
