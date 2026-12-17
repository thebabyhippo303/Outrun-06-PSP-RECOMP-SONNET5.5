#!/usr/bin/env python3
"""Check this port's UMD identity and ISO9660 extents before a build."""
import argparse
from pathlib import Path
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

DISC_BYTES = 634781696
DISC_SHA = "380bac2d6f03f9bf0f967d542db202f9acb21896fd2014eefdc947cae540428e"
SERIAL = b"ULUS-10064"
BOOT_BYTES = 3898568
BOOT_SHA = "ed52ee300304b821541b21be27b6c73b3d2d400ef2fb7d590ebdadab24a3706f"
EBOOT_BYTES = 3898912
EBOOT_SHA = "cf256c099aa66d3aa82e98076af4f8426d403f0c5db6ad3aab1309f703df1137"
DATA_BYTES = 584046592
# The relocated fixed-address executable the host loads (BOOT.BIN relocated to 0x08804000).
ELF_SHA = "02c1c502c7e01819c248327c38a0cd29cdbebda8f9d7f250e2e853890e7e2aaa"
ZIP_MAGIC = (b"PK\x03\x04", b"PK\x05\x06")
SEVENZ_MAGIC = b"7z\xbc\xaf\x27\x1c"


def sha(path):
    with path.open("rb") as f:
        h = hashlib.sha256()
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
        return h.hexdigest()


def check_elf(path):
    if not path.is_file() or path.stat().st_size > 32 << 20 or sha(path) != ELF_SHA:
        raise ValueError("Missing or mismatched ULUS10064.elf. Build the core from your disc.")


def check(path, *, art=False, boot=False):
    """Verify the ISO. Returns (size, BOOT.BIN size, ALL.PSP size), or the PNG or BOOT.BIN bytes."""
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
        if serial!=SERIAL:
            raise ValueError("This build requires the US ULUS-10064 UMD of OutRun 2006: Coast 2 Coast.")
        exe=find("PSP_GAME/SYSDIR/BOOT.BIN")
        enc=find("PSP_GAME/SYSDIR/EBOOT.BIN")
        data=find("PSP_GAME/USRDIR/ALL.PSP")
        if exe[1] != BOOT_BYTES or hashlib.sha256(read(*exe)).hexdigest() != BOOT_SHA:
            raise ValueError("Unsupported BOOT.BIN revision. Expected the original ULUS-10064 disc.")
        if enc[1] != EBOOT_BYTES or hashlib.sha256(read(*enc)).hexdigest() != EBOOT_SHA:
            raise ValueError("Unsupported EBOOT.BIN revision. Expected the original ULUS-10064 disc.")
        if data[1] != DATA_BYTES:
            raise ValueError("Unexpected ALL.PSP size.")
        if boot:
            return read(*exe)
        if art:
            pos, size = find("PSP_GAME/PIC1.PNG")
            if size > 2 << 20:
                raise ValueError("Invalid background image size.")
            return read(pos, size)
        return length,exe[1],data[1]


def archive_kind(path):
    with path.open("rb") as f:
        head = f.read(6)
    if head == SEVENZ_MAGIC:
        return "7z"
    if head[:4] in ZIP_MAGIC:
        return "zip"
    return None


def list_7z(path):
    """Return [(name, size)] of the files in a 7z archive using the 7z command."""
    try:
        out = subprocess.run(["7z", "l", "-slt", "-spd", "--", str(path)], check=True, text=True,
                             errors="replace", stdout=subprocess.PIPE, stderr=subprocess.DEVNULL).stdout
    except FileNotFoundError:
        raise ValueError("Reading a 7z archive needs the 7z command (install 7-Zip).")
    except subprocess.CalledProcessError:
        raise ValueError("Could not read the 7z archive.")
    items = []
    entry = None
    started = False
    for line in out.splitlines():
        if line.startswith("----------"):
            started = True
            continue
        if not started:
            continue
        if line.startswith("Path = "):
            entry = {"name": line[7:]}
            items.append(entry)
        elif entry is not None and " = " in line:
            key, value = line.split(" = ", 1)
            entry[key] = value
    return [(e["name"], int(e.get("Size") or 0)) for e in items
            if e.get("Folder") != "+" and not e.get("Attributes", "").startswith("D")]


def prepare(source, work):
    """Accept a plain ISO, or extract one verified ISO member of a ZIP or 7z archive under a fixed name."""
    path = source.expanduser().absolute()
    kind = archive_kind(path)
    if kind is None:
        check(path)
        return path
    work.mkdir(parents=True, exist_ok=True)
    if kind == "zip":
        archive = zipfile.ZipFile(path)
        images = [(f.filename, f.file_size) for f in archive.infolist()
                  if f.filename.lower().endswith(".iso")]
    else:
        archive = None
        images = [(n, s) for n, s in list_7z(path) if n.lower().endswith(".iso")]
    try:
        if len(images) != 1 or images[0][1] != DISC_BYTES:
            raise ValueError("Expected one complete OutRun 2006: Coast 2 Coast (USA) ISO in the archive.")
        dest = work / "disc.iso"
        if os.path.lexists(dest):
            if dest.is_file() and dest.stat().st_size == DISC_BYTES and sha(dest) == DISC_SHA:
                return dest
            raise ValueError("A different work/disc.iso already exists. Choose an extracted ISO instead.")
        if shutil.disk_usage(work).free < DISC_BYTES:
            raise ValueError("Need 635 MB of available disk space to extract the game.")
        with tempfile.TemporaryDirectory(dir=work, prefix=".import-") as staging:
            candidate = Path(staging) / "disc.iso"
            if kind == "zip":
                with archive.open(images[0][0]) as src, candidate.open("xb") as out:
                    shutil.copyfileobj(src, out, 1 << 20)
            else:
                with candidate.open("xb") as out:
                    rc = subprocess.run(["7z", "x", "-so", "-spd", "--", str(path), images[0][0]],
                                        stdout=out, stderr=subprocess.DEVNULL).returncode
                if rc != 0:
                    raise ValueError("7z could not extract the disc image.")
            check(candidate)
            if sha(candidate) != DISC_SHA:
                raise ValueError("Disc checksum mismatch. The extracted file was discarded.")
            os.link(candidate, dest)
    finally:
        if archive is not None:
            archive.close()
    return dest


ERRORS = (ValueError, OSError, struct.error, zipfile.BadZipFile, RuntimeError)
if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("iso", type=Path, help="ISO, ZIP or 7z archive holding the ISO")
    ap.add_argument("--prepare", type=Path, metavar="WORK", help="print the path to a verified ISO")
    ap.add_argument("--elf", type=Path, help="also check the prepared executable")
    ap.add_argument("--extract-boot", type=Path, metavar="OUT",
                    help="write the verified PSP_GAME/SYSDIR/BOOT.BIN from an ISO to OUT")
    args = ap.parse_args()
    try:
        if args.elf is not None:
            check_elf(args.elf)
        if args.extract_boot is not None:
            data = check(args.iso, boot=True)
            args.extract_boot.parent.mkdir(parents=True, exist_ok=True)
            args.extract_boot.write_bytes(data)
            print(f"Wrote {args.extract_boot} ({len(data)} bytes)")
        elif args.prepare is not None:
            print(prepare(args.iso, args.prepare.absolute()))
        else:
            print("ULUS-10064 · ISO %d bytes · BOOT.BIN %d · ALL.PSP %d" % check(args.iso))
    except ERRORS as e:
        sys.exit(f"Disc check failed: {e}")
