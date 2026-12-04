#!/usr/bin/env python3
"""Census of every non-ASCII character in the first-party tree.

Lists the distinct codepoints per file together with their GBK
encoding, so the codepage damage can be told apart from the text that
was always there.  Read-only: it never writes.
"""
import collections
import os
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SKIP = {"third_party", "build", ".git", "node_modules", "__pycache__"}
SUFFIXES = {".cpp", ".h", ".hpp", ".c", ".cc", ".md",
             ".txt", ".py", ".json", ".yml", ".yaml"}


def first_party_files(root: pathlib.Path):
    """Yield every first-party file under *root*.

    The skip directories are pruned **during** the walk, not filtered
    afterwards.  That ordering is the whole point: `build/` can hold
    directories whose ACL denies `stat` to this process (a generated
    `certs` folder is the usual offender), and a post-filter would
    already have asked the filesystem about them.  `Path.rglob` cannot
    prune, and `is_file()` on such a directory raises `PermissionError`
    instead of answering False, so the walk aborts with a traceback
    rather than a report.

    `os.walk` lets us cut the branch off before it is ever descended
    into, and `onerror` swallows the remaining unreadable corners
    instead of aborting the census.
    """
    for dirpath, dirnames, filenames in os.walk(root, onerror=lambda e: None):
        here = pathlib.Path(dirpath)
        # Prune in place so os.walk does not descend into them.
        dirnames[:] = [d for d in dirnames if d not in SKIP]
        for name in filenames:
            path = here / name
            try:
                if not path.is_file():
                    continue
                rel = path.relative_to(root)
            except OSError:
                # Unreadable entry: not a file we can census.
                continue
            if path.suffix not in SUFFIXES:
                continue
            yield path, rel


def main() -> int:
    per_file = collections.defaultdict(collections.Counter)
    for path, rel in first_party_files(ROOT):
        try:
            raw = path.read_bytes()
        except OSError:
            continue
        if any(b > 127 for b in raw):
            text = raw.decode("utf-8", errors="replace")
            for ch in text:
                if ord(ch) > 127:
                    per_file[str(rel)][ch] += 1

    for name in sorted(per_file):
        counter = per_file[name]
        print(name)
        for ch, n in sorted(counter.items()):
            gbk = ch.encode("gbk", errors="replace").hex(" ")
            print(f"    U+{ord(ch):04X} x{n:<4} gbk={gbk}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
