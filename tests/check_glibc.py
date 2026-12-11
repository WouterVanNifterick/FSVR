# Checks that Debian 13 and later can run FSVR's Linux binaries: every glibc version one needs, as readelf
# reads them from its .gnu.version_r, must be 2.39 or older, the glibc of ubuntu-24.04, which is where the
# Linux files are built (Debian 13 has 2.41). A newer one is what "GLIBC_2.43 not found" says when a plug-in
# fails to load there; what a loaded binary then does is not checked here.
#
#   python tests/check_glibc.py bin installer/dist   checks every ELF file under them
#
# Needs readelf, from binutils.
import glob, os, re, subprocess, sys

MAX = (2, 39)


def is_elf(path):
    with open(path, "rb") as f:
        return f.read(4) == b"\x7fELF"


def needs(path):
    out = subprocess.run(["readelf", "-V", path], capture_output=True, text=True, errors="replace")
    if out.returncode:
        sys.exit("readelf could not read " + path)
    found, section = set(), False
    for line in out.stdout.splitlines():
        if line.startswith("Version "):   # a section header: the needs one and no other carries the versions
            section = line.startswith("Version needs")
            continue
        m = re.search(r"Name: GLIBC_(\d+)\.(\d+)", line) if section else None
        if m:
            found.add((int(m.group(1)), int(m.group(2))))
    return found


def check(paths):
    found = []
    for p in paths:
        found += [p] if os.path.isfile(p) else glob.glob(os.path.join(p, "**", "*"), recursive=True)
    files = [f for f in found if os.path.isfile(f) and is_elf(f)]
    bad = 0
    for f in files:
        too_new = sorted(v for v in needs(f) if v > MAX)
        if too_new:
            bad += 1
            print("%s: needs %s" % (f, " ".join("GLIBC_%d.%d" % v for v in too_new)))
    print("check_glibc: %d files, %s" % (len(files), "%d needing a newer glibc" % bad if bad else
                                         "all run on Debian 13"))
    return bad == 0 and len(files) > 0


if __name__ == "__main__":
    sys.exit(0 if check(sys.argv[1:]) else 1)
