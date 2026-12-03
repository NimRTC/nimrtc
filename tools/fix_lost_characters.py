#!/usr/bin/env python3
"""Repair the characters that a lossy decode destroyed outright.

`tools/fix_gbk_mojibake.py` repairs the shapes whose bytes survived
(the em dash, the arrow, the section sign).  This script handles the
other shape: a multi-byte character that was **cut in half** by a
decoder, so that only U+FFFD REPLACEMENT CHARACTER is left and the
original bytes are gone for good.

Those bytes cannot be recovered mechanically, so each repair is written
out by hand, with the sentence it belongs to as the justification.  The
`REPAIRS` table below is the whole change: every entry names the file,
the damaged text, and what it should say.

The script refuses to touch anything it was not told about: it only
writes a file when that file still holds the exact damaged bytes the
table was written for.  A file that already holds the repaired text is
left alone and reported as clean -- otherwise the repair could not be
run twice, and `--check` could not tell "already fixed" from "fixed by
something else".

Usage:
    python tools/fix_lost_characters.py [--check] [paths...]
"""
import argparse
import pathlib
import sys

# file -> list of (damaged bytes, replacement bytes)
#
# Every replacement is justified in the comment above it.  The damaged
# bytes are written with explicit escapes so that this script cannot
# itself be damaged by the mistake it repairs.
#
# The damage comes in two byte-level shapes:
#
#   * the U+FFFD REPLACEMENT CHARACTER (`ef bf bd`), which is what a
#     decoder leaves behind when it cannot represent a byte sequence;
#   * a lone `a7`, which is what the section sign becomes when its
#     leading UTF-8 byte is dropped (`c2 a7` -> `a7`).  The file is
#     then not even valid UTF-8.
#
# The repairs work on bytes rather than on decoded text, because a
# file that carries the second shape cannot be decoded at all.
REPAIRS = {
    "specs/slices/v1-dtls-cert-outside-submodule.md": [
        # "**3. <X>突出在 `hardware.yml`" -- the item says the *conflict*
        # is in `hardware.yml`: the v3 side merged "build MSVC + run the
        # harness + publish the evidence" into one step, while the
        # `8d502dd4` side inserted a certificate step between the
        # original two.  Taking either side alone is wrong, which is
        # exactly what the sentence says.
        ("**3. \ufffd\ufffd\ufffd突出在".encode("utf-8"),
         "**3. 冲突突出在".encode("utf-8")),
    ],
    "specs/slices/v1-install-tree-module-closure.md": [
        # "## 需<Y>" -- every other slice spec in the tree writes this
        # heading as "## 需求" (18 occurrences); this file and
        # `v6-writeset-slice-boundary.md` lost the second character.
        ("## 需\ufffd\ufffd\ufffd".encode("utf-8"),
         "## 需求".encode("utf-8")),
    ],
    "specs/slices/v6-writeset-slice-boundary.md": [
        ("## 需\ufffd\ufffd\ufffd".encode("utf-8"),
         "## 需求".encode("utf-8")),
    ],
    "specs/slices/v1-path-change-report.md": [
        # "### 四、path-change 记<X>：私有协作" -- the heading names what
        # the section is about: the path-change *record*.  The list of
        # the other three headings in the same file ("一、", "二、",
        # "三、") is in the same shape.
        ("path-change 记\ufffd\ufffd：".encode("utf-8"),
         "path-change 记录：".encode("utf-8")),
    ],
    "specs/slices/r6-svc-receive-vp9.md": [
        # "（不<X><Y>解全部层 —— 那是浪费）" -- the receiver decodes only
        # up to the requested layer, not every layer above it.
        ("（不\ufffd\ufffd解全部层".encode("utf-8"),
         "（不要解全部层".encode("utf-8")),
        # "（默认 0 = 只解基<X>）" -- the base layer.
        ("只解基\ufffd\ufffd）".encode("utf-8"),
         "只解基层）".encode("utf-8")),
        # "（祖先必解，更高不<X>）" -- the layers above the requested one
        # are not decoded.
        ("更高不\ufffd\ufffd\ufffd）".encode("utf-8"),
         "更高不解析）".encode("utf-8")),
    ],
    "tests/acceptance/v1-rtcp-processor-collaborator/acceptance.test.cjs": [
        # "三个 std::function 形<X>的缝" -- the collaborator's three
        # narrow seams are std::function *shaped*.
        ("std::function 形\ufffd\ufffd\ufffd的缝".encode("utf-8"),
         "std::function 形状的缝".encode("utf-8")),
        # "判据 3：必须有<X>钟的缝" -- the clock seam (`RtcpClock`).
        ("判据 3：必须有\ufffd\ufffd\ufffd钟的缝".encode("utf-8"),
         "判据 3：必须有时钟的缝".encode("utf-8")),
        # "判据 8：必须有<X>帧请求的适配器" -- the frame-request adapter
        # (the assertion above it matches `RtcpFrameRequestAdapter`).
        ("判据 8：必须有\ufffd\ufffd帧请求的适配器".encode("utf-8"),
         "判据 8：必须有视频帧请求的适配器".encode("utf-8")),
    ],
    "tests/test_engine_video_params.cpp": [
        # "RFC 8692 <X>3 defines three values" -- RFC 8692 section 3
        # ("Content Hints") is where the three values are defined.
        #
        # The damage here is the byte-level shape: a lone `a7`, the
        # section sign without its UTF-8 leading byte.  The file is not
        # valid UTF-8 at this point, which is why the repair works on
        # bytes.
        ("RFC 8692 \xa73 defines".encode("latin-1"),
         "RFC 8692 §3 defines".encode("utf-8")),
    ],
}


def repair_bytes(raw: bytes, replacements):
    """Apply the given (damaged, replacement) byte pairs.

    Every pair must be present exactly once: a pair that is missing
    means the file is not the one this table was written for, and a
    pair that is present more than once means the repair would be
    ambiguous.
    """
    for damaged, replacement in replacements:
        count = raw.count(damaged)
        if count != 1:
            raise ValueError(
                "expected exactly one occurrence of %r, found %d"
                % (damaged, count))
        raw = raw.replace(damaged, replacement)
    return raw


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="*", default=None,
                    help="files to repair; defaults to the whole table")
    ap.add_argument("--check", action="store_true",
                    help="report the damage without writing it back")
    args = ap.parse_args()

    root = pathlib.Path(__file__).resolve().parent.parent
    files = ([root / p for p in args.paths] if args.paths
             else [root / rel for rel in REPAIRS])

    broken = 0
    repaired = 0
    for path in files:
        rel = path.relative_to(root).as_posix()
        if rel not in REPAIRS:
            print("%s: not in the repair table" % rel)
            broken += 1
            continue
        if not path.exists():
            # The table names a file this tree does not have.  That is
            # not damage: a slice spec that is not in this checkout
            # cannot carry damage either.  Reporting it as broken
            # would make the check red for a reason that has nothing
            # to do with encoding.
            print("%s: absent from this tree" % rel)
            continue
        raw = path.read_bytes()

        # A file that already holds the repaired text is clean.  This
        # is the state the tree is in after the repair has been run
        # once, and it has to be distinguishable from a file that still
        # holds the damage -- otherwise `--check` reports the repaired
        # tree as broken, and the repair cannot be run twice.
        if all(repaired_bytes in raw
               for _, repaired_bytes in REPAIRS[rel]):
            print("%s: clean" % rel)
            continue

        try:
            fixed = repair_bytes(raw, REPAIRS[rel])
        except ValueError as exc:
            print("%s: %s" % (rel, exc))
            broken += 1
            continue
        if fixed == raw:
            print("%s: nothing to repair" % rel)
            continue
        # The repaired file must be valid UTF-8: a repair that leaves
        # the file undecodable would be worse than the damage it
        # fixed.
        try:
            fixed.decode("utf-8")
        except UnicodeDecodeError as exc:
            print("%s: the repair would leave the file invalid UTF-8 (%s)"
                  % (rel, exc))
            broken += 1
            continue
        broken += 1
        if args.check:
            print("%s: damaged" % rel)
        else:
            path.write_bytes(fixed)
            print("%s: repaired" % rel)
            repaired += 1

    if args.check and broken:
        print("%d file(s) still carry lost characters" % broken)
        return 1
    if repaired:
        print("%d file(s) repaired" % repaired)
    return 0


if __name__ == "__main__":
    sys.exit(main())
