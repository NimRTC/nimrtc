#!/usr/bin/env python3
"""Repair the GBK mojibake in the C++ sources.

A tool opened the UTF-8 sources with a Chinese-codepage decoder (GBK)
and saved them back.  The damage has one cause and several shapes.

A multi-byte UTF-8 sequence was consumed two bytes at a time by the
GBK decoder.  The first two bytes of a three-byte sequence are a valid
GBK pair all by themselves, so they became one Chinese character; the
third byte was then paired with the byte that followed it.  That pair
was usually invalid, so the decoder replaced both bytes with one
question mark -- which is why the space after an em dash disappears:

    "\u2014 "  (e2 80 94 20)  ->  U+9225 + "?"

When the third byte and the byte after it happen to form a valid GBK
pair, no question mark is left and the damage is longer:

    "\u2192B"  (e2 86 92 42)  ->  U+922B + U+6255

A two-byte sequence that is a valid GBK pair all by itself lost
nothing but the character:

    "\u00a7"  (c2 a7)  ->  U+6402
    "\u00d7"  (c3 97)  ->  U+8133

Some files were written back in GBK rather than in UTF-8, so there the
damage sits at the byte level:

    "\u2014"  ->  e2 80 3f  ->  e2 80 94 20

Registering the observed shapes one by one is what failed before: the
table only knew `U+9225 + "?"` and `U+922B + "?"`, so the no-question-
mark run `U+922B U+6255` and the silent single characters slipped
through, and a file that held Chinese prose was skipped wholesale by a
`has_foreign_cjk` guard even though the damage sat right next to
genuine Chinese.

So the repair does not match shapes -- it reverses the mangling.  A
run of damaged characters is encoded back to GBK and decoded as UTF-8,
which is exactly the inverse of what the bad tool did.  The result is
accepted only if it is plausible: it must start with a typographic
character and hold nothing but typographic characters and printable
ASCII.  That keeps genuine Chinese intact -- `\u4e00` encodes to d2 bb,
which decodes as `\u04bb`, a letter, not a typographic character, so it
is rejected -- while accepting every shape of the damage, including
ones nobody has seen yet.

A trailing question mark is the half-eaten third byte: the two bytes it
swallowed are restored by trying each possible third byte followed by
the space.

The rules are written with explicit escapes so that this script cannot
be damaged by the same mistake it repairs.

Usage:
    python tools/fix_gbk_mojibake.py [--check] [paths...]
    python tools/fix_gbk_mojibake.py --self-test
"""
import argparse
import os
import pathlib
import sys

# The typographic characters the damage can have produced.  A reversed
# run must start with one of these (or be one on its own) and hold
# nothing outside this set and printable ASCII.  It is what tells the
# damage apart from Chinese prose: a Chinese character reverses to a
# letter, a damaged symbol reverses to a symbol.
TYPOGRAPHIC = set("\u2014\u2013\u2022\u2190\u2192\u2194\u00a7\u00d7\u00b1")

# The single characters that are damaged all by themselves: a two-byte
# UTF-8 sequence that was a valid GBK pair.  Unlike a longer run they
# stand alone, so they are matched by value rather than by context.
SILENT_FIXES = {
    "\u6402": "\u00a7",     # section sign
    "\u8133": "\u00d7",     # multiplication sign
}

# U+FFFD REPLACEMENT CHARACTER.  It is what a decoder produces when it
# meets a byte sequence it cannot make sense of, so its presence in a
# source file means the file was written through a decoder that lost
# bytes.  It is never legitimate in this tree's sources: they are UTF-8,
# and a UTF-8 file that decodes cleanly cannot contain one.
#
# **Repairable: U+FFFD followed by "?"**  The pair is the em dash or
# the arrow with the space it ate, and is restored like the shapes
# above.
#
# **Not repairable: U+FFFD standing alone or next to a CJK character.**
# A multi-byte character was cut in half and the missing half is gone.
# Nothing can restore it; it has to be edited by hand.
REPLACEMENT_CHAR = "\ufffd"

# Damaged bytes -> the bytes they were before the mangling, for the
# files that were written back in GBK.  Neither sequence can occur in
# valid UTF-8, so these rules cannot touch healthy text.
BYTE_FIXES = [
    (b"\xe2\x80\x3f", b"\xe2\x80\x94 "),   # em dash, space eaten
    (b"\xe2\x86\x3f", b"\xe2\x86\x92 "),   # rightwards arrow, space eaten
]

# The third byte of a three-byte UTF-8 sequence, tried in order when a
# run ends in the question mark that ate it.  The first two bytes say
# which sequence it was, so the likely third byte is tried first: the
# em dash for `e2 80`, the arrow (then the left arrow) for `e2 86`.
THIRD_BYTES = {
    b"\xe2\x80": (0x94, 0x93, 0xa2),
    b"\xe2\x86": (0x92, 0x94, 0x90),
}
THIRD_BYTES_DEFAULT = (0x94, 0x92, 0x93, 0xa2, 0x91, 0x90, 0xbd)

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

# The range of the CJK unified ideographs, used to delimit a run of
# damaged characters.
CJK_RANGES = [
    (0x3400, 0x4DBF),
    (0x4E00, 0x9FFF),
    (0xF900, 0xFAFF),
]


def is_cjk(ch: str) -> bool:
    code = ord(ch)
    return any(low <= code <= high for low, high in CJK_RANGES)


def is_plausible(text: str) -> bool:
    """True if a reversed run looks like the text the damage was made of.

    It must start with a typographic character -- the damage always ate
    a symbol -- and hold nothing but typographic characters and
    printable ASCII.  Chinese prose reverses to letters, which fails
    the first test, so it is never mistaken for damage.
    """
    if not text or text[0] not in TYPOGRAPHIC:
        return False
    return all(ch in TYPOGRAPHIC or 0x20 <= ord(ch) < 0x7f for ch in text)


def encode_cp936(text: str) -> bytes:
    """The bytes a CP936 decoder read as `text`.

    `gbk` is the codec without the single-byte euro: CP936 maps 0x80 to
    U+20AC, but Python's `gbk` has no encoding for it.  The mapping is
    restored here so a run that contains it reverses exactly too.
    """
    out = bytearray()
    for ch in text:
        if ch == "\u20ac":
            out += b"\x80"
        else:
            out += ch.encode("gbk")
    return bytes(out)


def is_run_char(ch: str) -> bool:
    """True for a character the damage can produce inside a run."""
    return is_cjk(ch) or ch == "\u20ac"


def reverse_run(raw: bytes, tail: str):
    """The text a damaged byte sequence was, and how much of `tail` it ate.

    `raw` is the GBK encoding of the damaged characters.  The GBK
    decoder consumed bytes two at a time, so the last pair may have
    swallowed characters that are still in `tail`.  Try to complete
    `raw` with the start of `tail` and decode the whole as UTF-8: the
    first completion that yields plausible text is the one that was
    meant.  Returns (text, consumed) or None.
    """
    # `tail` comes from a file decoded with `surrogateescape`, so it can
    # hold lone surrogates -- bytes that were never valid UTF-8 in the
    # first place.  Encoding them back with the same handler returns the
    # original bytes instead of raising, which is what this function
    # wants: it only ever asks "what did this byte sequence mean".
    tail_bytes = tail.encode("utf-8", "surrogateescape")
    for eaten in range(min(len(tail), 3), -1, -1):
        try:
            decoded = (raw + tail_bytes[:eaten]).decode("utf-8")
        except UnicodeDecodeError:
            continue
        if not is_plausible(decoded):
            continue
        # A sequence that ends in a complete character is the whole of
        # what was there.  One that ends mid-character took the next
        # character with it -- that is what the question mark ate -- so
        # the space it swallowed is restored.
        joined = raw + tail_bytes[:eaten]
        if len(joined) == len(decoded.encode("utf-8")):
            return decoded, eaten
        # The eaten bytes are only partly known: the decoder took a
        # whole character and the run has only its first bytes.  Emit
        # what can be said and leave the rest of the run for the next
        # pass -- it decodes on its own.
        return decoded + " ", eaten
    return None


def repair_text(text: str) -> str:
    """Reverse every run of damaged characters in `text`."""
    # U+FFFD + "?" is the em dash shape one step further along: a
    # decoder that produced U+FFFD instead of a mangled CJK character
    # wrote the whole damaged sequence back as U+FFFD, and the question
    # mark that the invalid pair left behind is still there.
    text = text.replace(REPLACEMENT_CHAR + "?", "\u2014 ")
    out = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if is_run_char(ch):
            j = i
            while j < n and is_run_char(text[j]):
                j += 1
            tail = text[j:]
            try:
                raw = encode_cp936(text[i:j])
            except UnicodeEncodeError:
                raw = None
            if j - i == 1 and text[i] in SILENT_FIXES:
                # A single damaged character is indistinguishable from a
                # Chinese one by value alone; it is only decided by
                # context.  Genuine Chinese sits inside a word, next to
                # another Chinese character; the damage sits alone,
                # next to ASCII.  So fix it only when neither neighbour
                # is Chinese.
                prev = text[i - 1] if i else " "
                nxt = text[j] if j < n else " "
                if not is_cjk(prev) and not is_cjk(nxt):
                    out.append(SILENT_FIXES[text[i]])
                    i = j
                    continue
                out.append(text[i:j])
                i = j
                continue
            if j < n and text[j] == "?":
                # The question mark is the half-eaten third byte: the
                # pair swallowed the byte that followed, which was a
                # space.
                whole = None
                if raw is not None:
                    if (raw + b"\xbd").decode("utf-8", "ignore") == \
                            REPLACEMENT_CHAR:
                        # The GBK encoding of U+FFFD itself: the decoder
                        # already gave up on this sequence, and the
                        # question mark is all that is left of it.  It
                        # was the em dash shape.
                        whole = "\u2014 "
                    for third in THIRD_BYTES.get(raw[-2:], THIRD_BYTES_DEFAULT):
                        if whole is not None:
                            break
                        try:
                            decoded = (raw + bytes([third, 0x20])).decode(
                                "utf-8")
                        except UnicodeDecodeError:
                            continue
                        if is_plausible(decoded):
                            whole = decoded
                            break
                if whole is not None:
                    out.append(whole)
                    i = j + 1
                    continue
            elif raw is not None:
                result = reverse_run(raw, tail)
                if result is not None:
                    whole, eaten = result
                    out.append(whole)
                    i = j + eaten
                    continue
            out.append(text[i:j])
            i = j
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def repair_bytes(raw: bytes) -> bytes:
    for broken, whole in BYTE_FIXES:
        raw = raw.replace(broken, whole)
    text = raw.decode("utf-8", errors="surrogateescape")
    return repair_text(text).encode("utf-8", errors="surrogateescape")


def iter_sources(root: pathlib.Path):
    """Every first-party file under `root`, with the skip rules applied.

    The walk prunes directories as it descends instead of filtering the
    results afterwards: on Windows a symlinked directory inside a
    skipped tree (`.zelto/worktrees/...`) raises while `rglob` tries to
    descend into it, and pruning never opens it.
    """
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames
                       if d not in SKIP_DIRS and not d.startswith("build")]
        for name in filenames:
            path = pathlib.Path(dirpath) / name
            if path.suffix.lower() in BINARY_SUFFIXES:
                continue
            yield path


def damaged_files(root: pathlib.Path) -> list:
    """Every first-party file that still carries the damage."""
    found = []
    for path in sorted(iter_sources(root)):
        try:
            raw = path.read_bytes()
        except OSError:
            continue
        if repair_bytes(raw) != raw:
            found.append(path)
            continue
        # A file that holds U+FFFD but cannot be repaired is still
        # damaged: the check has to report it even though no rule can
        # change it.
        if REPLACEMENT_CHAR in raw.decode("utf-8", errors="replace"):
            found.append(path)
    return found


def _self_test() -> int:
    """Check the repair against the damage it has to undo.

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
        # The same lead character, but the next two bytes happened to
        # be a valid GBK pair, so there is no question mark: the run
        # is two Chinese characters and reverses whole.
        (b"\xe9\x88\xab\xe6\x89\x95", b"\xe2\x86\x92B"),
        # A section sign and a multiplication sign: the whole pair is
        # a valid GBK character, so only the character changed.
        (b"\xe6\x90\x826.4.3", b"\xc2\xa76.4.3"),
        (b"\xe8\x84\xb3100 Hz", b"\xc3\x97100 Hz"),
        # The decoder gave up entirely: U+FFFD written back as GBK,
        # followed by the question mark.
        (b"\xe9\x94\x9f?the seam", b"\xe2\x80\x94 the seam"),
        # The same damage in a file that was written back in GBK, so
        # the mangled character sits at the byte level.
        (b"\xe2\x80\x3fthe seam", b"\xe2\x80\x94 the seam"),
        (b"\xe2\x86\x3fengine demux", b"\xe2\x86\x92 engine demux"),
        # A damaged sequence whose tail is itself not valid UTF-8 (a
        # binary-ish byte that only survives as a lone surrogate): the
        # repair must give up on this run instead of raising.  A file
        # like this is reported by `damaged_files`, which is the point --
        # the check exists to report damage, not to crash on it.
        (b"\xe9\x88?a \xff b", b"\xe9\x88?a \xff b"),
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

    # Chinese prose must not be touched: a Chinese character reverses to
    # a letter, and a lone damaged character is only fixed when it does
    # not sit inside a Chinese word.
    chinese = ("// \u6402\u4f4f\u4e86 = held, \u4e00\u4e2a = one\n").encode("utf-8")
    if repair_bytes(chinese) != chinese:
        failures.append("Chinese text was modified")

    # The same damage in a file that also holds Chinese prose is still
    # repaired: the guard must not skip the whole file.
    mixed = ("// \u63e1\u624b \u64026.4.3 \u4e00\u4e2a\n").encode("utf-8")
    want = ("// \u63e1\u624b \u00a76.4.3 \u4e00\u4e2a\n").encode("utf-8")
    if repair_bytes(mixed) != want:
        failures.append("damage next to Chinese prose was not repaired")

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
        holds_replacement = REPLACEMENT_CHAR in fixed.decode(
            "utf-8", errors="replace")
        if holds_replacement:
            # Either the repairable shape (U+FFFD + "?") or the
            # unrepairable one (a byte sequence that was cut in half).
            # Both are reported; the repair step tells them apart.
            unrepairable += 1
            print(f"{path}: holds U+FFFD - a byte sequence was cut in "
                  f"half; any part that is not a recoverable pattern must "
                  f"be restored by hand")
        if fixed == raw:
            continue
        broken_files += 1
        if args.check:
            print(f"{path}: damaged")
        else:
            path.write_bytes(fixed)
            print(f"{path}: repaired")
    if unrepairable:
        print(f"{unrepairable} file(s) hold U+FFFD")
        return 1
    if args.check and broken_files:
        print(f"{broken_files} file(s) still carry the mojibake")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
