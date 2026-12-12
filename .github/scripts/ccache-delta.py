#!/usr/bin/env python3
"""The compiler cache a recipe lane saves (.github/workflows/ci-recipe.yml).

A lane restores master's whole cache (the base), then its own branch's delta on
top. Only master saves bases. Every other ref saves a delta: the cache files
this build created or used that the base did not hold as they are now. A delta
is usually far smaller than a base, so open pull requests fit in the
repository's 10 GB of Actions cache beside master's bases.

    snapshot DIR LIST        write DIR's files (relative path, size) to LIST
    merge SRC DIR            move SRC's files into DIR, replacing any there
    delta DIR LIST SINCE OUT copy into OUT each file of DIR that LIST lacks or
                             lists with another size, and that this build used
                             (mtime at or after SINCE, in epoch seconds:
                             ccache touches a cache file each time it reads it)

Paths are relative to the cache directory and use '/'. ccache's tmp/ and lock
files are left out. Runs on the lanes' Linux, macOS and Windows runners.
"""
import os
import shutil
import sys


def files(root):
    """Yield (relative path, absolute path) for the cache files under root."""
    for dirpath, dirnames, filenames in os.walk(root):
        rel_dir = os.path.relpath(dirpath, root).replace(os.sep, "/")
        if rel_dir == ".":
            rel_dir = ""
            dirnames[:] = [d for d in dirnames if d not in ("tmp", "lock")]
        for name in filenames:
            if name.endswith(".lock"):
                continue
            rel = f"{rel_dir}/{name}" if rel_dir else name
            yield rel, os.path.join(dirpath, name)


def snapshot(root, out):
    with open(out, "w", encoding="utf-8") as f:
        n = 0
        for rel, path in files(root) if os.path.isdir(root) else ():
            f.write(f"{os.path.getsize(path)}\t{rel}\n")
            n += 1
    print(f"snapshot: {n} files in {root}")


def merge(src, root):
    n = 0
    if os.path.isdir(src):
        for rel, path in list(files(src)):
            dest = os.path.join(root, *rel.split("/"))
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            os.replace(path, dest)
            n += 1
        shutil.rmtree(src)
    print(f"merge: {n} files from {src}")


def delta(root, listing, since, out):
    base = {}
    with open(listing, encoding="utf-8") as f:
        for line in f:
            size, rel = line.rstrip("\n").split("\t", 1)
            base[rel] = int(size)
    since = float(since)
    n = total = 0
    for rel, path in files(root):
        st = os.stat(path)
        if st.st_mtime < since or base.get(rel) == st.st_size:
            continue
        dest = os.path.join(out, *rel.split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        shutil.copy2(path, dest)
        n += 1
        total += st.st_size
    print(f"delta: {n} files, {total / 1e6:.1f} MB")
    return n


def main(argv):
    cmd, args = argv[1], argv[2:]
    if cmd == "snapshot":
        snapshot(*args)
    elif cmd == "merge":
        merge(*args)
    elif cmd == "delta":
        delta(*args)
    else:
        sys.exit(f"unknown command {cmd!r}")


if __name__ == "__main__":
    main(sys.argv)
