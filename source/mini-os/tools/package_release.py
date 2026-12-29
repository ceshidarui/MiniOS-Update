#!/usr/bin/env python3
"""Package the MiniOS release build (3.1) directory + zip into ../publish-3.1/."""

import hashlib
import os
import shutil
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROJECT = os.path.dirname(ROOT)
VER = "3.1.1"
PUBDIR = os.path.join(PROJECT, "publish-%s" % VER)
OUT = os.path.join(PUBDIR, "mini-os-%s" % VER)

KEEP_SRC = True


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    # Read the release notes before the target directory is wiped.
    note_text = None
    src_note = os.path.join(ROOT, "docs", "release-notes-%s.md" % VER)
    if os.path.exists(src_note):
        with open(src_note, encoding="utf-8") as f:
            note_text = f.read()

    if os.path.isdir(os.path.dirname(OUT)):
        shutil.rmtree(os.path.dirname(OUT))
    os.makedirs(OUT)
    def copy_tree(src, dst):
        os.makedirs(dst, exist_ok=True)
        for name in os.listdir(src):
            p = os.path.join(src, name)
            if name in ("qemu-root", "__pycache__", "build"):
                continue
            if os.path.isdir(p):
                copy_tree(p, os.path.join(dst, name))
            else:
                shutil.copy2(p, os.path.join(dst, name))

    for d in ("src", "tools"):
        copy_tree(os.path.join(ROOT, d), os.path.join(OUT, d))
    for f in ("Makefile",):
        shutil.copy2(os.path.join(ROOT, f), os.path.join(OUT, f))
    for f in ("README.md",):
        p = os.path.join(ROOT, f)
        if os.path.exists(p):
            shutil.copy2(p, os.path.join(OUT, f))

    shutil.copy2(os.path.join(ROOT, "build", "kernel.bin"),
                 os.path.join(OUT, "kernel.bin"))
    vhdx = os.path.join(OUT, "MiniOS-v%s.vhdx" % VER)
    shutil.copy2(os.path.join(ROOT, "build", "mini-os.vhdx"), vhdx)
    shutil.copy2(os.path.join(ROOT, "build", "mini-os.raw"),
                 os.path.join(OUT, "mini-os-%s.raw" % VER))
    shutil.copy2(os.path.join(ROOT, "build", "mini-os-part.img"),
                 os.path.join(OUT, "mini-os-part.img"))
    efi = os.path.join(ROOT, "build", "BOOTX64.EFI")
    if os.path.exists(efi):
        shutil.copy2(efi, os.path.join(OUT, "BOOTX64.EFI"))

    if note_text:
        with open(os.path.join(OUT, "README-发布说明.md"), "w",
                  encoding="utf-8") as f:
            f.write(note_text)
        with open(os.path.join(os.path.dirname(OUT),
                               "release-notes-%s.md" % VER), "w",
                  encoding="utf-8") as f:
            f.write(note_text)

    ksha = sha256(os.path.join(OUT, "kernel.bin"))
    upd = '{"latest":"%s","kernel":"kernel.bin","sha256":"%s"}' % (VER, ksha)
    with open(os.path.join(OUT, "update.txt"), "w", encoding="utf-8") as f:
        f.write(upd)
    print("kernel.bin", os.path.getsize(os.path.join(OUT, "kernel.bin")), ksha)
    print("update.txt", upd)
    print("vhdx", os.path.getsize(vhdx))

    zpath = os.path.join(PUBDIR, "mini-os-%s.zip" % VER)
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for base, _, files in os.walk(OUT):
            for name in files:
                full = os.path.join(base, name)
                rel = os.path.relpath(full, OUT)
                z.write(full, os.path.join("mini-os-v%s" % VER, rel))
    print("zip", os.path.getsize(zpath), zpath)
    print("zip sha256", sha256(zpath))


if __name__ == "__main__":
    main()
