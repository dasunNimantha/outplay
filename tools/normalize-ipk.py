#!/usr/bin/env python3
"""Rewrites an .ipk so every timestamp inside it is 2015-01-01 and every file belongs to root.

webOS 5's package verifier unpacks control.tar.gz and data.tar.gz with an old GNU tar and treats
any warning as a failure ("-5: ipk verified failed"). ares-package stamps files with the build
time, so a TV whose clock is behind (one that fell back to 2020 without network time) sees them
as "in the future" and refuses the package. A fixed date in the past also makes builds
reproducible. Contents, modes and order are unchanged.

    tools/normalize-ipk.py dist/com.dasun.outplay_0.7.6_arm.ipk
"""
import gzip
import io
import sys
import tarfile

STAMP = 1420070400  # 2015-01-01T00:00:00Z
AR_MAGIC = b"!<arch>\n"


def read_ar(data):
    if not data.startswith(AR_MAGIC):
        raise SystemExit("not an ar archive")
    members, offset = [], len(AR_MAGIC)
    while offset < len(data):
        header = data[offset:offset + 60]
        if len(header) < 60 or header[58:60] != b"`\n":
            raise SystemExit("broken ar header")
        name = header[:16].decode().strip()
        size = int(header[48:58].strip())
        members.append((name, header, data[offset + 60:offset + 60 + size]))
        offset += 60 + size + (size & 1)
    return members


def ar_header(name, size, mode):
    fields = [name.ljust(16), str(STAMP).ljust(12), "0".ljust(6), "0".ljust(6), mode.ljust(8), str(size).ljust(10)]
    return ("".join(fields) + "`\n").encode()


def normalize_tar_gz(blob):
    source = tarfile.open(fileobj=io.BytesIO(blob), mode="r:gz")
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as out:
        for member in source.getmembers():
            content = source.extractfile(member) if member.isfile() else None
            member.mtime = STAMP
            member.uid = member.gid = 0
            member.uname = member.gname = "root"
            out.addfile(member, content)
    packed = io.BytesIO()
    with gzip.GzipFile(fileobj=packed, mode="wb", mtime=STAMP, filename="") as gz:
        gz.write(raw.getvalue())
    return packed.getvalue()


def main(path):
    with open(path, "rb") as f:
        members = read_ar(f.read())
    out = bytearray(AR_MAGIC)
    for name, header, body in members:
        if name.rstrip("/").endswith(".tar.gz"):
            body = normalize_tar_gz(body)
        mode = header[40:48].decode().strip() or "100644"
        out += ar_header(name, len(body), mode) + body
        if len(body) & 1:
            out += b"\n"
    with open(path, "wb") as f:
        f.write(out)


if __name__ == "__main__":
    for package in sys.argv[1:] or sys.exit(__doc__):
        main(package)
