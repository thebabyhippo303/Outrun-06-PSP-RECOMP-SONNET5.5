#!/usr/bin/env python3
"""Check this port's UMD identity and ISO9660 extents before a build."""
import argparse
from pathlib import Path
import hashlib
import os
import shutil
import struct
import sys
import tempfile
import zipfile

DISC_BYTES = 882704384
DISC_SHA = "ccb7c185e66a2a19994d8ee4cc6254524a1048158be89978bacdd3fb65ad61f1"
EBOOT_SHA = "2f98c884f9c46b2e801b4ea660bb05f34d9fbd411f7e3adf88fba229d373d4c2"
ELF_SHA = "698abb3c05808d7357515707420d1992c94e2ac8756d9edbc1295f85eedc5988"


def sha(path):
    with path.open("rb") as f:
        h = hashlib.sha256()
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
        return h.hexdigest()


def check_elf(path):
    if not path.is_file() or path.stat().st_size > 32 << 20 or sha(path) != ELF_SHA:
        raise ValueError("Missing or mismatched ULUS10064.elf. Build the core from your disc.")


def check(path, *, art=False):
    length = path.stat().st_size
    with path.open("rb") as disk:
        def read(pos, size):
            if not (0 <= pos <= length - size):
                raise ValueError("Incomplete ISO. Extract the entire disc before building.")
            disk.seek(pos)
            data = disk.read(size)
            if len(data) != size:
                raise ValueError("Disc read failed.")
            return data
        pvd = read(16*2048, 2048)
        if pvd[:7] != b"\x01CD001\x01" or struct.unpack_from("<H",pvd,128)[0] != 2048:
            raise ValueError("Expected an uncompressed PSP ISO with 2048-byte sectors.")
        if struct.unpack_from("<I",pvd,80)[0]*2048 > length:
            raise ValueError("Truncated disc. Its volume descriptor exceeds the file length.")
        def extent(record):
            return struct.unpack_from("<I",record,2)[0]*2048, struct.unpack_from("<I",record,10)[0]
        def find(name):
            entry = pvd[156:190]
            for part in name.split("/"):
                off, n = extent(entry)
                if not entry[25]&2 or n > 16*1024*1024:
                    raise ValueError("Invalid ISO directory")
                directory = read(off,n)
                i=0
                while i < n:
                    size=directory[i]
                    if not size:
                        i=(i//2048+1)*2048
                        continue
                    if size < 34 or i+size > n:
                        raise ValueError("Invalid directory record")
                    entry=directory[i:i+size]
                    i+=size
                    if entry[33:33+entry[32]].split(b";")[0] == part.encode():
                        break
                else:
                    raise ValueError("Missing disc member "+name)
            off, n = extent(entry)
            if n == 0 or off+n > length:
                raise ValueError("Truncated disc member "+name)
            return off, n
        pos,n=find("UMD_DATA.BIN")
        serial=read(pos,min(n,32)).split(b"|")[0]
        if serial!=b"ULUS-10064":
            raise ValueError("This build requires the Japanese ULUS-10064 UMD.")
        exe=find("PSP_GAME/SYSDIR/EBOOT.BIN")
        data=find("PSP_GAME/USRDIR/PACKFILE.BIN")
        if exe[1] != 3255168 or hashlib.sha256(read(*exe)).hexdigest() != EBOOT_SHA:
            raise ValueError("Unsupported EBOOT revision. Expected the original ULUS-10064 disc.")
        if data[1] != 557414400:
            raise ValueError("Unexpected PACKFILE size.")
        if art:
            pos, size = find("PSP_GAME/PIC1.PNG")
            if size > 2 << 20:
                raise ValueError("Invalid background image size.")
            return read(pos, size)
        return length,exe[1],data[1]


def prepare(source, work):
    """Accept a plain ISO or extract one verified ZIP member under a fixed name."""
    path = source.expanduser().absolute()
    if path.suffix.lower() != ".zip":
        check(path)
        return path
    work.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(path) as archive:
        images = [f for f in archive.infolist() if f.filename.lower().endswith(".iso")]
        if len(images) != 1 or images[0].file_size != DISC_BYTES:
            raise ValueError("Expected one complete Japanese Wonder Adventure ISO in the ZIP.")
        dest = work / "disc.iso"
        if os.path.lexists(dest):
            if dest.is_file() and dest.stat().st_size == DISC_BYTES and sha(dest) == DISC_SHA:
                return dest
            raise ValueError("A different work/disc.iso already exists. Choose an extracted ISO instead.")
        if shutil.disk_usage(work).free < DISC_BYTES:
            raise ValueError("Need 883 MB of available disk space to extract the game.")
        with tempfile.TemporaryDirectory(dir=work, prefix=".import-") as staging:
            candidate = Path(staging) / "disc.iso"
            with archive.open(images[0]) as src, candidate.open("xb") as out:
                shutil.copyfileobj(src, out, 1 << 20)
            check(candidate)
            if sha(candidate) != DISC_SHA:
                raise ValueError("Disc checksum mismatch. The extracted file was discarded.")
            os.link(candidate, dest)
    return dest


ERRORS = (ValueError, OSError, struct.error, zipfile.BadZipFile, RuntimeError)
if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("iso", type=Path)
    ap.add_argument("--prepare", type=Path, metavar="WORK", help="print the path to a verified ISO")
    ap.add_argument("--elf", type=Path, help="also check the prepared executable")
    args = ap.parse_args()
    try:
        if args.elf is not None:
            check_elf(args.elf)
        if args.prepare is not None:
            print(prepare(args.iso, args.prepare.absolute()))
        else:
            print("ULUS-10064 · ISO %d bytes · EBOOT %d · PACKFILE %d" % check(args.iso))
    except ERRORS as e:
        sys.exit(f"Disc check failed: {e}")
