#!/usr/bin/env python3
"""fetch-tmb.py: Duke Nukem 3D's AdLib instruments, D3DTIMBR.TMB (the same in the
shareware and the full game), for tmb2bank.

  fetch-tmb.py [--grp DUKE3D.GRP] out.tmb

Without --grp it is taken from the shareware 1.3D as 3D Realms gave it out
(3dduke13.zip, the release of ps2max32/gamedata, checked by its SHA-256): the
GRP inside DN3DSW13.SHR inside the zip. Only the TMB is written."""

import hashlib
import io
import struct
import sys
import urllib.request
import zipfile

URL = "https://github.com/ps2max32/gamedata/releases/download/v1/3dduke13.zip"
SHA256 = "c67efd179022bc6d9bde54f404c707cbcbdc15423c20be72e277bc2bdddf3d0e"


def tmb_of(grp):
    if grp[:12] != b"KenSilverman":
        sys.exit("fetch-tmb.py: not a GRP")
    (n,) = struct.unpack("<I", grp[12:16])
    at = 16 + n * 16
    for i in range(n):
        name = grp[16 + i * 16 : 28 + i * 16].rstrip(b"\0")
        (size,) = struct.unpack("<I", grp[28 + i * 16 : 32 + i * 16])
        if name == b"D3DTIMBR.TMB" and size == 3328:
            return grp[at : at + size]
        at += size
    sys.exit("fetch-tmb.py: no D3DTIMBR.TMB in the GRP")


def main():
    args = sys.argv[1:]
    if len(args) == 3 and args[0] == "--grp":
        with open(args[1], "rb") as f:
            grp = f.read()
        out = args[2]
    elif len(args) == 1:
        with urllib.request.urlopen(URL, timeout=120) as r:
            z = r.read()
        if hashlib.sha256(z).hexdigest() != SHA256:
            sys.exit("fetch-tmb.py: 3dduke13.zip is not the one expected")
        shr = zipfile.ZipFile(io.BytesIO(z)).read("DN3DSW13.SHR")
        grp = zipfile.ZipFile(io.BytesIO(shr)).read("DUKE3D.GRP")
        out = args[0]
    else:
        sys.exit("usage: fetch-tmb.py [--grp DUKE3D.GRP] out.tmb")
    with open(out, "wb") as f:
        f.write(tmb_of(grp))


main()
