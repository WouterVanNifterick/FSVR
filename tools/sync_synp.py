#!/usr/bin/env python3
"""Copy synp, the patch library's own repository (its spec, its SQL and its conformance vectors), into synp/, as
hollow/ is kept in step with Hollow: never edited here, only replaced from a commit of synp.

The copy is the files synp's HEAD commit holds, byte for byte (taken with `git show`, so the other checkout's
uncommitted changes stay out). Files the commit no longer has are deleted. synp/SYNP.stamp records the commit and a
hash of the files copied: SHA-256 over one line `<sha-256 of the file's bytes> <path>` per file, in path order, the
stamp left out, as the FS1x editor's copy hashes its own. The conformance runner (src/selftest/synp_conformance.cpp)
fails when the copy no longer matches its stamp.

    python tools/sync_synp.py                       from the checkout beside this repository, ../synp
    python tools/sync_synp.py C:/path/to/synp       from another checkout
    python tools/sync_synp.py --check               only say whether synp/ matches its stamp

Exit 1 when --check finds a difference, 2 when the synp checkout cannot be read.
"""

import hashlib
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
COPY = ROOT / "synp"
STAMP = COPY / "SYNP.stamp"


def tree_hash(files: dict) -> str:
    """The hash of a set of files: SHA-256 over `<sha-256 of the bytes> <path>` lines, in path order."""
    lines = "".join(f"{hashlib.sha256(files[path]).hexdigest()} {path}\n" for path in sorted(files))
    return hashlib.sha256(lines.encode("utf-8")).hexdigest()


def copied_files() -> dict:
    """The files of synp/ but the stamp, by their path under it."""
    out = {}
    for path in COPY.rglob("*"):
        if path.is_file() and path != STAMP:
            out[path.relative_to(COPY).as_posix()] = path.read_bytes()
    return out


def stamp_of() -> dict:
    out = {}
    for line in STAMP.read_text(encoding="utf-8").splitlines():
        key, _, value = line.partition(" ")
        if key:
            out[key] = value.strip()
    return out


def check() -> int:
    if not STAMP.exists():
        print("synp/ has no SYNP.stamp")
        return 1
    want = stamp_of().get("tree")
    have = tree_hash(copied_files())
    if want != have:
        print(f"synp/ does not match its stamp: tree {have}, stamped {want}")
        return 1
    print(f"synp/ matches synp {stamp_of().get('commit', '?')}")
    return 0


def git(repo: Path, *args: str) -> bytes:
    return subprocess.run(["git", "-C", str(repo), *args], capture_output=True, check=True).stdout


def sync(repo: Path) -> int:
    try:
        commit = git(repo, "rev-parse", "HEAD").decode().strip()
        names = [n for n in git(repo, "ls-tree", "-r", "--name-only", "-z", "HEAD").decode("utf-8").split("\0") if n]
    except (subprocess.CalledProcessError, FileNotFoundError) as error:
        print(f"cannot read the synp checkout {repo}: {error}")
        return 2
    files = {name: git(repo, "show", f"HEAD:{name}") for name in names}
    old = copied_files() if COPY.exists() else {}
    for path in old:
        if path not in files:
            (COPY / path).unlink()
    for path, data in files.items():
        target = COPY / path
        if old.get(path) != data:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
    for folder in sorted((p for p in COPY.rglob("*") if p.is_dir()), key=lambda p: len(p.parts), reverse=True):
        if not any(folder.iterdir()):
            folder.rmdir()
    STAMP.write_bytes(f"commit {commit}\ntree {tree_hash(files)}\n".encode("utf-8"))
    changed = sum(1 for p in files if old.get(p) != files[p]) + sum(1 for p in old if p not in files)
    print(f"synp/ is synp {commit[:9]}: {len(files)} files, {changed} changed")
    return 0


def main() -> int:
    args = sys.argv[1:]
    if args == ["--check"]:
        return check()
    repo = Path(args[0]) if args else ROOT.parent / "synp"
    return sync(repo)


if __name__ == "__main__":
    sys.exit(main())
