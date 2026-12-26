#!/usr/bin/env python3
"""package.py ELF DIST [CHECK_ELF]: writes the ELF, the start-up check, the websrv homebrew ZIP and SHA256SUMS (reproducible)."""
import hashlib, pathlib, shutil, sys, zipfile

elf, dist = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
root = pathlib.Path(__file__).resolve().parent.parent
dist.mkdir(parents=True, exist_ok=True)
out = dist / "ProsperoTorrent.elf"
shutil.copyfile(elf, out)
outs = [out]
if len(sys.argv) > 3:
    outs.append(dist / "ProsperoTorrent-check.elf")
    shutil.copyfile(sys.argv[3], outs[1])
files = [("eboot.elf", elf), ("homebrew.js", root / "packaging/homebrew.js"), ("sce_sys/icon0.png", root / "packaging/icon0.png"),
         ("LICENSE.txt", root / "LICENSE"), ("THIRD_PARTY.txt", root / "docs/THIRD_PARTY.md")]
zpath = dist / "ProsperoTorrent-homebrew.zip"
with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for name, src in files:
        info = zipfile.ZipInfo("ProsperoTorrent/" + name, (2026, 1, 1, 0, 0, 0))
        info.compress_type, info.create_system = zipfile.ZIP_DEFLATED, 3
        info.external_attr = (0o100755 if name.endswith(".elf") else 0o100644) << 16
        z.writestr(info, src.read_bytes())
sums = "".join("%s  %s\n" % (hashlib.sha256(p.read_bytes()).hexdigest(), p.name) for p in (*outs, zpath))
(dist / "SHA256SUMS").write_text(sums, newline="\n")
print(sums, end="")
