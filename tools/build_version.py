"""Identify clean release checkouts for local and container builds."""
from pathlib import Path
import re
import subprocess
import sys


def build_version(source, git="git"):
    def query(*args):
        return subprocess.check_output(
            [git, "--no-optional-locks", "-C", str(source), *args], stderr=subprocess.DEVNULL
        ).decode(errors="replace").rstrip("\n")

    version = "unknown build"
    try:
        if Path(query("rev-parse", "--show-toplevel")).resolve() != source.resolve():
            return version
        version = query("rev-parse", "--short", "HEAD")
        if query("status", "--porcelain", "--untracked-files=normal"):
            return version + "-dirty"
        tags = query("tag", "--points-at", "HEAD", "--sort=-version:refname", "--list", "v[0-9]*")
        for tag in tags.splitlines():
            if re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", tag):
                return tag
    except (OSError, subprocess.CalledProcessError):
        pass
    return version


if __name__ == "__main__":
    print(build_version(Path(sys.argv[1]), sys.argv[2]))
