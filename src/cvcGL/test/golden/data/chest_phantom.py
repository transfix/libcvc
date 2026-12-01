#!/usr/bin/env python3
# chest_phantom.py — makes chest_phantom.tar.gz, the synthetic CT the material_classes golden
# classifies in place of a patient scan. Nothing in it comes from a scan: an axial cut through a
# chest drawn from ellipses and discs, in a FUMPE package's layout (share/chest-phantom/: ct.rawiv
# as DICOM stored values, HU + 1024, 16-bit; mask.rawiv, a "clot" on the same grid; ct.json), so the
# golden reads it exactly as the demo reads cvcpkg://cvc/fumpe-pat001.
#
#   python3 chest_phantom.py [out.tar.gz]       # the standard library only; the same bytes each run
#
# Air around the body; a fat layer under the skin; soft tissue; two lungs; a contrast-filled aorta
# and pulmonary artery, the artery holding a clot (soft tissue, the mask); a vertebra, a sternum and
# ribs. Edges are blurred a voxel (partial volume) and a little noise is added (a fixed generator).

import gzip
import io
import struct
import sys
import tarfile

NX, NY, NZ = 128, 104, 4
ROOT = "share/chest-phantom/"


def ellipse(x, y, cx, cy, rx, ry):
    return ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2 <= 1.0


def material(x, y):
    """HU at (x, y) and whether it is the clot. +y runs to the back, as a DICOM image's rows do
    (row 0 at the front), so the vertebra is at large y and the sternum at small y."""
    if not ellipse(x, y, 64, 52, 58, 44):
        return -1000.0, False                                   # air
    for cx, cy in ((64, 86), (64, 16)):                         # vertebra (back), sternum (front)
        if ellipse(x, y, cx, cy, 8 if cy > 52 else 6, 7 if cy > 52 else 4):
            return 700.0, False
    for cx, cy in ((14, 64), (16, 38), (112, 38), (114, 64), (32, 82), (96, 82)):
        if ellipse(x, y, cx, cy, 3.5, 3.5):                     # ribs
            return 600.0, False
    if not ellipse(x, y, 64, 52, 54, 40):
        return -100.0, False                                    # fat under the skin
    if ellipse(x, y, 80, 72, 6, 6):
        return 320.0, False                                     # descending aorta (the left)
    if ellipse(x, y, 54, 40, 8, 8):                             # right pulmonary artery ...
        if ellipse(x, y, 52, 38, 4, 3.5):
            return 45.0, True                                   # ... and the clot in it
        return 300.0, False
    if ellipse(x, y, 36, 54, 17, 26) or ellipse(x, y, 94, 54, 17, 26):
        return -850.0, False                                    # lungs
    return 40.0, False                                          # soft tissue


def main(out):
    hu = [[material(x, y) for x in range(NX)] for y in range(NY)]
    # Partial volume: a 3x3 mean of the HU in plane.
    blurred = [[0.0] * NX for _ in range(NY)]
    for y in range(NY):
        for x in range(NX):
            s = n = 0
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    xx, yy = x + dx, y + dy
                    if 0 <= xx < NX and 0 <= yy < NY:
                        s += hu[yy][xx][0]
                        n += 1
            blurred[y][x] = s / n
    seed = 12345
    ct, mask = bytearray(), bytearray()
    for z in range(NZ):
        for y in range(NY):
            for x in range(NX):
                seed = (seed * 1103515245 + 12345) & 0x7FFFFFFF
                noise = ((seed >> 16) % 17) - 8                   # -8 .. 8 HU
                stored = int(round(blurred[y][x] + noise + 1024))
                ct += struct.pack(">H", max(0, min(65535, stored)))
                mask.append(1 if hu[y][x][1] else 0)

    def rawiv(data):
        header = struct.pack(">6f2I3I3f3f", 0, 0, 0, NX - 1, NY - 1, NZ - 1, NX * NY * NZ,
                             (NX - 1) * (NY - 1) * (NZ - 1), NX, NY, NZ, 0, 0, 0, 1, 1, 1)
        return header + bytes(data)

    meta = (b'{"ct": "ct.rawiv", "mask": "mask.rawiv", "ct_values": "DICOM stored values", '
            b'"rescale_slope": 1, "rescale_intercept": -1024, "units_after_rescale": "HU", '
            b'"source": "synthetic: chest_phantom.py, no scan"}\n')
    tar_bytes = io.BytesIO()
    with tarfile.open(fileobj=tar_bytes, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name, data in (("ct.rawiv", rawiv(ct)), ("mask.rawiv", rawiv(mask)),
                           ("ct.json", meta)):
            info = tarfile.TarInfo(ROOT + name)
            info.size, info.mtime, info.mode = len(data), 0, 0o644
            tar.addfile(info, io.BytesIO(data))
    with open(out, "wb") as f:
        with gzip.GzipFile(fileobj=f, mode="wb", mtime=0, filename="") as gz:
            gz.write(tar_bytes.getvalue())


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "chest_phantom.tar.gz")
