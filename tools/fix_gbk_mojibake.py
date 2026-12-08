#!/usr/bin/env python3
"""Repair the GBK mojibake in the C++ sources.

A tool opened the UTF-8 sources with a Chinese-codepage decoder (GBK)
and saved them back.  The damage has two shapes.

A three-byte UTF-8 sequence whose first two bytes form a valid GBK
pair became that single GBK character.  The third byte was then paired
with the byte that followed it; that pair was invalid, so the decoder
replaced both bytes with one question mark.

    "—"  (e2 80 94)  ->  U+9225 + "?"
    "→"  (e2 86 92)  ->  U+922B + "?"

The byte that followed the character was a space, and it was consumed
by the invalid pair, so the space has to come back.  The question mark
is the marker of the damage and is removed with it.

    "— the"  ->  U+9225 + "?" + "the"  ->  "— the"

A two-byte UTF-8 sequence that is a valid GBK pair all by itself lost
nothing but the character.

    "§"  (c2 a7)  ->  U+6402
    "×"  (c3 97)  ->  U+8133

Some files were written back in GBK rather than in UTF-8, so there the
damage sits at the byte level: the GBK encoding of the mangled
character followed by the question mark.

    "—"  ->  e2 80 3f  ->  e2 80 94 20

The first shape leaves a question mark behind, so it cannot be
confused with anything else.  The second leaves no trace, and the
character it leaves behind is a Chinese one -- a file that was Chinese
to begin with would look exactly the same.  The second shape is
therefore only repaired in a file that holds no other Chinese.

The rules are written with explicit escapes so that this script cannot
be damaged by the same mistake it repairs.

Usage:
    python tools/fix_gbk_mojibake.py [--check] [paths...]
    python tools/fix_gbk_mojibake.py --self-test
"""
import argparse
import pathlib
import sys

# Damage that left a question mark behind.  The mark is part of the
# damage, so these rules are safe to apply anywhere.
MARKED_FIXES = [
    ("\u9225?", "\u2014 "),   # em dash and the space it ate
    ("\u922b?", "\u2192 "),   # rightwards arrow and the space it ate
]

# Damage that left no trace: the whole UTF-8 sequence fitted into one
# GBK character, so only that character changed.  These rules rewrite a
# Chinese character into a Latin one, which is wrong if the file was
# Chinese to begin with -- so they only apply to a file that holds no
# other Chinese text (see repair_bytes).
SILENT_FIXES = [
    ("\u6402", "\u00a7"),     # section sign
    ("\u8133", "\u00d7"),     # multiplication sign
]

# The Chinese characters the damage itself produces.  Any other
# Chinese in a file means the file was Chinese to begin with.
DAMAGED_CJK = {"\u9225", "\u922b", "\u6402", "\u8133"}

# U+FFFD REPLACEMENT CHARACTER.  It is what a decoder produces when it
# meets a byte sequence it cannot make sense of, so its presence in a
# source file means the file was written through a decoder that lost
# bytes.  It is never legitimate in this tree's sources: they are UTF-8,
# and a UTF-8 file that decodes cleanly cannot contain one.
#
# Two shapes of damage produce it, and only one of them is repairable.
#
# **Repairable: U+FFFD followed by "?"**  This is the same damage as
# the `U+9225 + "?"` shape above, but one step further along: a
# decoder that produced U+FFFD (rather than a mangled CJK character)
# and then wrote the file back encoded the *whole* damaged sequence as
# U+FFFD, followed by the question mark that the invalid pair left
# behind.  The intended character is an em dash or an arrow -- the two
# shapes this tool already knows -- so the pair is restored here too.
#
# **Not repairable: U+FFFD standing alone or next to a CJK character.**
# A multi-byte character was cut in half and the missing half is gone.
# Nothing can restore it; it has to be edited by hand.
REPLACEMENT_CHAR = "\ufffd"

# The repairable U+FFFD shapes: U+FFFD + "?" -> the character it was.
REPLACEMENT_FIXES = [
    ("\ufffd?", "\u2014 "),   # em dash and the space it ate
    ("\ufffd?", "\u2192 "),   # rightwards arrow and the space it ate
]

# The range of the CJK unified ideographs, used to tell a file that
# was Chinese to begin with from a file that only carries the damage.
CJK_RANGES = [
    (0x3400, 0x4DBF),
    (0x4E00, 0x9FFF),
    (0xF900, 0xFAFF),
]


def is_cjk(ch: str) -> bool:
    code = ord(ch)
    return any(low <= code <= high for low, high in CJK_RANGES)


# Damaged bytes -> the bytes they were before the mangling, for the
# files that were written back in GBK.  Neither sequence can occur in
# valid UTF-8, so these rules cannot touch healthy text.
BYTE_FIXES = [
    (b"\xe2\x80\x3f", b"\xe2\x80\x94 "),   # em dash, space eaten
    (b"\xe2\x86\x3f", b"\xe2\x86\x92 "),   # rightwards arrow, space eaten
]

# Directories that are never first-party sources.  `.zelto` holds the
# runtime's version worktrees: they are separate working copies of
# older revisions, so they legitimately carry the damage their revision
# has.  Repainting them would edit another branch's tree.
SKIP_DIRS = {"third_party", "build", ".git", "node_modules", "__pycache__",
             ".zelto"}

# File extensions that are never first-party sources.  A binary carries
# arbitrary bytes, and U+FFFD is what a decoder makes of a byte
# sequence it cannot represent -- so scanning a `.obj` or a `.dll`
# reports damage that is not there.
BINARY_SUFFIXES = {
    ".obj", ".o", ".a", ".lib", ".so", ".dylib", ".dll", ".exe", ".pdb",
    ".ilk", ".bin", ".zip", ".tar", ".gz", ".7z", ".png", ".jpg", ".jpeg",
    ".gif", ".ico", ".pdf", ".wasm", ".pyc",
}


def repair_bytes(raw: bytes) -> bytes:
    for broken, whole in BYTE_FIXES:
        raw = raw.replace(broken, whole)
    text = raw.decode("utf-8", errors="surrogateescape")
    for broken, whole in MARKED_FIXES:
        text = text.replace(broken, whole)
    for broken, whole in REPLACEMENT_FIXES:
        text = text.replace(broken, whole)
    if not has_foreign_cjk(text):
        for broken, whole in SILENT_FIXES:
            text = text.replace(broken, whole)
    return text.encode("utf-8", errors="surrogateescape")


def has_foreign_cjk(text: str) -> bool:
    """True if the text holds Chinese that the damage did not produce.

    The silent damage turns one ASCII symbol into one Chinese
    character.  A file that already contained Chinese text would look
    the same, and rewriting every instance of that one character would
    corrupt the text that was always there.  So the silent rules only
    run on a file whose Chinese consists of nothing but the characters
    the damage itself produced.
    """
    for ch in text:
        if is_cjk(ch) and ch not in DAMAGED_CJK:
            return True
    return False


def damaged_files(root: pathlib.Path) -> list:
    """Every first-party file that still carries the damage."""
    found = []
    for path in sorted(root.rglob("*")):
        try:
            if not path.is_file():
                continue
        except OSError:
            # A symlink that points nowhere cannot be read.  On Windows
            # a directory symlink that was never materialised reports
            # as an unreadable entry, and `is_file()` raises rather
            # than answering False.  Either way the answer is "not a
            # file we can read", so skip it.
            continue
        if set(path.relative_to(root).parts) & SKIP_DIRS:
            continue
        # A sibling build directory (`build-svt-on`, `build-dav1d-on`, ...)
        # is build output too, not a source tree -- `.gitignore` already
        # treats the whole `build*/` family as artifacts.  SKIP_DIRS only
        # lists the exact name "build", so a `build-*` sibling used to be
        # scanned: its MSVC `.tlog` / `LastTest.log` files carry arbitrary
        # bytes, the decoder turns those into U+FFFD, and the gate then
        # reported damage that is not in any source file.  Skip any
        # directory whose name starts with "build".
        if any(part.startswith("build") for part in path.relative_to(root).parts):
            continue
        if path.suffix.lower() in BINARY_SUFFIXES:
            continue
        try:
            raw = path.read_bytes()
        except OSError:
            continue
        if any(broken in raw for broken, _ in BYTE_FIXES):
            found.append(path)
            continue
        text = raw.decode("utf-8", errors="replace")
        if any(broken in text for broken, _ in MARKED_FIXES):
            found.append(path)
            continue
        if REPLACEMENT_CHAR in text:
            # Either the repairable shape (U+FFFD + "?") or the
            # unrepairable one (a byte sequence that was cut in half).
            # Both are reported; the repair step tells them apart.
            found.append(path)
            continue
        if has_foreign_cjk(text):
            continue
        if any(broken in text for broken, _ in SILENT_FIXES):
            found.append(path)
    return found


def _self_test() -> int:
    """Check the repair table against the damage it has to undo.

    The fixtures are byte-level, because the damage has to be
    reproduced exactly.  A Windows CP936 decoder that cannot make
    sense of a byte sequence replaces the whole sequence with a single
    question mark, and the question mark swallows the byte that
    followed -- which is why the space after an em dash disappears.
    Python's own GBK codec behaves differently (it emits U+FFFD and
    keeps the space), so the codec cannot be used to regenerate the
    damage here.

    Each fixture is the damaged bytes followed by the bytes they have
    to turn back into.
    """
    failures = []

    fixtures = [
        # An em dash, written back as UTF-8: U+9225 + "?" + the text
        # that followed the swallowed space.
        (b"\xe9\x88\xa5?the seam", b"\xe2\x80\x94 the seam"),
        # A rightwards arrow, same shape.
        (b"\xe9\x88\xab?engine demux",
         b"\xe2\x86\x92 engine demux"),
        # A section sign and a multiplication sign: the whole pair is
        # a valid GBK character, so only the character changed.
        (b"\xe6\x90\x826.4.3", b"\xc2\xa76.4.3"),
        (b"\xe8\x84\xb3100 Hz", b"\xc3\x97100 Hz"),
        # The same damage in a file that was written back in GBK, so
        # the mangled character sits at the byte level.
        (b"\xe2\x80\x3fthe seam", b"\xe2\x80\x94 the seam"),
        (b"\xe2\x86\x3fengine demux", b"\xe2\x86\x92 engine demux"),
    ]

    for damaged, expected in fixtures:
        got = repair_bytes(damaged)
        if got != expected:
            failures.append(
                "%r -> %r, want %r"
                % (damaged, got, expected))

    # A healthy file must come out unchanged.
    healthy = ("// an em dash \u2014 a section \u00a7 and an arrow "
               "\u2192\n").encode("utf-8")
    if repair_bytes(healthy) != healthy:
        failures.append("healthy file was modified")

    # A file that was Chinese to begin with must not be touched: the
    # silent damage is indistinguishable from that Chinese text.
    chinese = ("// \u63e1\u624b = handshake, \u6402 = a hand\n"
               ).encode("utf-8")
    if repair_bytes(chinese) != chinese:
        failures.append("Chinese text was modified")

    # The same damage in a file with no Chinese of its own is still
    # repaired.
    latin = "// x \u6402 6.4.3\n".encode("utf-8")
    if repair_bytes(latin) != "// x \u00a7 6.4.3\n".encode("utf-8"):
        failures.append("silent damage was not repaired")

    # The repair has to be idempotent: running it twice must not
    # change the file a second time.
    for damaged, expected in fixtures:
        once = repair_bytes(damaged)
        if repair_bytes(once) != once:
            failures.append("not idempotent for %r" % damaged)

    # A file that holds U+FFFD must be **reported**, not silently
    # rewritten.  The bytes it stands for are gone, so no rule can
    # restore them -- and a tool that "repaired" such a file by
    # rewriting it as-is would leave the loss in place while claiming
    # the tree was clean.
    lost = "// a \ufffd lost byte\n".encode("utf-8")
    if repair_bytes(lost) != lost:
        failures.append("a file holding U+FFFD was rewritten")
    if REPLACEMENT_CHAR not in lost.decode("utf-8"):
        failures.append("the U+FFFD fixture does not carry U+FFFD")

    # The *recoverable* U+FFFD shape: U+FFFD + "?" is the em dash and
    # the arrow with the space it ate.  This one must be repaired.
    recovered = "// a \ufffd?em dash\n".encode("utf-8")
    if repair_bytes(recovered) != "// a \u2014 em dash\n".encode("utf-8"):
        failures.append("the recoverable U+FFFD shape was not repaired")

    if failures:
        print("fix_gbk_mojibake self-test FAILED:")
        for line in failures:
            # The console may be a GBK code page, which cannot encode
            # every character the damage produces.
            print("  - %s" % line.encode("ascii", "backslashreplace").decode())
        return 1
    print("fix_gbk_mojibake self-test passed.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="*", default=None,
                    help="files to repair; defaults to the whole tree")
    ap.add_argument("--check", action="store_true",
                    help="report the damage without writing it back")
    ap.add_argument("--self-test", action="store_true",
                    help="verify the repair rules against the damage "
                         "they have to undo")
    args = ap.parse_args()

    if args.self_test:
        return _self_test()

    root = pathlib.Path(__file__).resolve().parent.parent
    paths = ([pathlib.Path(p) for p in args.paths]
             if args.paths else damaged_files(root))
    if not paths:
        print("no damage found")
        return 0

    broken_files = 0
    unrepairable = 0
    for path in paths:
        raw = path.read_bytes()
        fixed = repair_bytes(raw)
        if fixed == raw:
            # The rules did not apply to this file.  The only reason a
            # file reaches here without being changed is the
            # unrepairable damage: a U+FFFD that is *not* followed by
            # a question mark, meaning a multi-byte character was cut
            # in half and the missing half is gone.  Nothing can
            # restore it; the file has to be edited by hand.
            text = raw.decode("utf-8", errors="replace")
            leftover = text
            for broken, whole in REPLACEMENT_FIXES:
                leftover = leftover.replace(broken, whole)
            if REPLACEMENT_CHAR in leftover:
                unrepairable += 1
                print(f"{path}: unrepairable - the file holds U+FFFD "
                      f"(REPLACEMENT CHARACTER) that is not part of a "
                      f"recoverable pattern; the lost bytes must be "
                      f"restored by hand")
            continue
        broken_files += 1
        if args.check:
            print(f"{path}: damaged")
        else:
            path.write_bytes(fixed)
            print(f"{path}: repaired")
    if unrepairable:
        print(f"{unrepairable} file(s) hold U+FFFD and cannot be repaired "
              f"automatically")
        return 1
    if args.check and broken_files:
        print(f"{broken_files} file(s) still carry the mojibake")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
