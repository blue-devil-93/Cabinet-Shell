#!/usr/bin/env python3
"""Populate a MinGW-w64 GTK3 sysroot from the MSYS2 package repository.

Cross-compiling from Linux needs Windows GTK3 headers and import libraries.
Linux distributions do not package those, so this script pulls the packages
MSYS2 itself ships and unpacks them into a private prefix.  No root, no
system changes.

    python3 scripts/gtk_sysroot.py            # -> ~/gtkroot/mingw64
    make CROSS=x86_64-w64-mingw32- \
         PKG_CONFIG_LIBDIR=$HOME/gtkroot/mingw64/lib/pkgconfig

Needs: python3, zstd, a mingw-w64 cross toolchain (headers/crt come from it).
"""
import io
import os
import re
import subprocess
import sys
import tarfile
import urllib.request

MIRROR = "https://mirror.msys2.org/mingw/mingw64"
OUT = os.environ.get("GTK_SYSROOT", os.path.expanduser("~/gtkroot"))

# The cross toolchain from the distribution already provides these.
SKIP = {
    "mingw-w64-x86_64-gcc",
    "mingw-w64-x86_64-gcc-libs",
    "mingw-w64-x86_64-binutils",
    "mingw-w64-x86_64-crt",
    "mingw-w64-x86_64-headers-git",
    "mingw-w64-x86_64-libwinpthread",
    "mingw-w64-x86_64-winpthreads",
    "mingw-w64-x86_64-libgcc",
    "mingw-w64-x86_64-libstdc++",
}

ROOTS = ["mingw-w64-x86_64-gtk3", "mingw-w64-x86_64-gdk-pixbuf2"]


def fetch(url):
    with urllib.request.urlopen(url, timeout=180) as response:
        return response.read()


def unpack(blob, destination):
    """MSYS2 packages are zstd-compressed tarballs; tarfile cannot read
    those directly, so decompress through the zstd binary first."""
    plain = subprocess.run(["zstd", "-d", "-c"], input=blob,
                           stdout=subprocess.PIPE, check=True).stdout
    tarfile.open(fileobj=io.BytesIO(plain)).extractall(destination)


def dependency_names(entries):
    """'foo>=1.2' and 'foo=1.2' both mean the package 'foo'."""
    return [re.split(r"[<>=]", entry, maxsplit=1)[0] for entry in entries]


def load_package_db():
    raw = fetch(f"{MIRROR}/mingw64.db")
    if raw[:2] == b"\x28\xb5":  # zstd magic
        raw = subprocess.run(["zstd", "-d", "-c"], input=raw,
                             stdout=subprocess.PIPE, check=True).stdout

    archive = tarfile.open(fileobj=io.BytesIO(raw))
    packages = {}

    for member in archive.getmembers():
        if not member.name.endswith("/desc"):
            continue
        text = archive.extractfile(member).read().decode("utf-8", "replace")
        fields, key = {}, None
        for line in text.splitlines():
            if line.startswith("%") and line.endswith("%"):
                key = line.strip("%")
                fields[key] = []
            elif key and line.strip():
                fields[key].append(line.strip())

        name = (fields.get("NAME") or [""])[0]
        if not name:
            continue
        packages[name] = {
            "version": (fields.get("VERSION") or [""])[0],
            "filename": (fields.get("FILENAME") or [""])[0],
            "depends": fields.get("DEPENDS") or [],
        }

    return packages


def main():
    db = load_package_db()
    if "mingw-w64-x86_64-gtk3" not in db:
        print("error: gtk3 not in the MSYS2 package database")
        return 1

    wanted, stack = set(), list(ROOTS)
    while stack:
        name = stack.pop()
        if name in wanted or name in SKIP:
            continue
        if not name.startswith("mingw-w64-x86_64-"):
            continue
        if name not in db:
            print(f"  (skipping unknown package {name})")
            continue
        wanted.add(name)
        stack.extend(dependency_names(db[name]["depends"]))

    os.makedirs(OUT, exist_ok=True)
    print(f"{len(wanted)} packages -> {OUT}")

    for index, name in enumerate(sorted(wanted), 1):
        package = db[name]
        print(f"  [{index}/{len(wanted)}] {name} {package['version']}")
        blob = fetch(f"{MIRROR}/{package['filename']}")
        unpack(blob, OUT)

    print(f"done. use PKG_CONFIG_LIBDIR={OUT}/mingw64/lib/pkgconfig")
    return 0


if __name__ == "__main__":
    sys.exit(main())
