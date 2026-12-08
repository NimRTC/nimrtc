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
    "specs/slices/v1-4x-parallel-enablement.md": [
        # "**本片不<X>** —— 三个理由：" -- the sentence says the slice does
        # *not* sink the stats fields.  The section heading above it is
        # "统计字段为什么本片不动", and the same file uses "不下沉" for
        # exactly this scope cut in two other places (§「不做」: "**不做**
        # 下沉**统计字段**"; §范围: "**统计字段本片不下沉**").  The
        # sentence reads "看起来同样该下沉。**本片不下沉** —— 三个理由：".
        ("**本片不\ufffd\ufffd\ufffd**".encode("utf-8"),
         "**本片不下沉**".encode("utf-8")),
    ],
    "tests/acceptance/v1-4x-parallel-enablement/acceptance.test.cjs": [
        # "manifest 同步、默认<X>不变" -- the list enumerates what the
        # static assertions cover.  The acceptance criterion it belongs
        # to is titled "运行时行为零改变：默认值不变", and the test below
        # asserts exactly that ("四个扁平配置键的默认值与本片基线一致"),
        # so the phrase is "默认值不变".
        #
        # The pattern is anchored on "manifest 同步、" because the bare
        # "默认值不变" also occurs in a test *name* further down: an
        # unanchored pattern would be ambiguous, and the repair refuses
        # to guess.
        ("manifest 同步、默认\ufffd\ufffd不变".encode("utf-8"),
         "manifest 同步、默认值不变".encode("utf-8")),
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
    "specs/slices/v1-bwe-loss-window.md": [
        # "任何不产<X>窗口化比率的调用方" -- a caller that does not
        # *produce* a windowed loss rate.  The repo's own wording for
        # this shape is "不产出" (see `docs/plan/post-v1.4-gap-inventory.md`:
        # "不产出像..."), and the sentence continues "的调用方（自定义
        # `INetFeedback` 实现、单元测试直接构造 `BweFeedback`）都走原路径" --
        # i.e. callers that never compute the windowed ratio.
        #
        # The pattern is anchored on "任何不产" so the bare "产出" cannot
        # match elsewhere: the repair refuses to guess.
        ("任何不产\ufffd\ufffd窗口化比率".encode("utf-8"),
         "任何不产出窗口化比率".encode("utf-8")),
    ],
    "tests/acceptance/v5-writeset-acceptance/writeset-ownership.cjs": [
        # "共同<X>治理动作" -- the slices that changed the plan *jointly*
        # perform one governance action, so none of them may be judged
        # out-of-bounds for it.  The source wording is ADR-085
        # ("改计划**就是**治理动作") and this same file says it at
        # line 274; here the adjective is "共同的" (a shared action).
        #
        # Anchored on "共同" -- the bare "治理动作" occurs at line 274 too,
        # so an unanchored pattern would be ambiguous.
        ("共同\ufffd\ufffd治理动作".encode("utf-8"),
         "共同的治理动作".encode("utf-8")),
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


def is_clean(raw: bytes, replacements) -> bool:
    """Does this file still hold the damage the table was written for?

    The test is "the **damaged** bytes are gone", NOT "the repaired
    bytes are present".  The repaired text can legitimately occur
    elsewhere in the file -- the phrase "默认值不变" appears in a test
    *name* as well as in the comment -- and a presence test would then
    call a still-damaged file "clean".  That is the one answer this
    tool must never give: a check that reports damaged text as clean
    lets the damage through the gate.
    """
    return not any(damaged in raw for damaged, _ in replacements)


def _self_test() -> int:
    """Verify the repair rules against the damage they have to undo.

    The interesting case is the **false clean**: a file that still holds
    the damage but whose *repaired* text also occurs somewhere else in
    it.  The tool must report that file as damaged, because a check
    that calls it clean would let the damage through the gate.  That is
    the bug this self-test exists to catch.
    """
    failures = []

    # 1. Every repair rule must turn its own damaged bytes into valid
    #    UTF-8 that no longer holds U+FFFD.
    #
    #    The rule is exercised on the *damaged pattern itself*, not on
    #    the file on disk: the tree is normally already repaired, so the
    #    on-disk bytes no longer contain the damage and the rule would
    #    (correctly) decline to apply.
    for rel, pairs in REPAIRS.items():
        for damaged, replacement in pairs:
            try:
                fixed = repair_bytes(damaged, [(damaged, replacement)])
            except ValueError as exc:
                failures.append("%s: the repair does not apply to its own "
                                "damaged bytes: %s" % (rel, exc))
                continue
            if b"\xef\xbf\xbd" in fixed:
                failures.append("%s: the repair leaves U+FFFD behind"
                                % rel)
            try:
                fixed.decode("utf-8")
            except UnicodeDecodeError as exc:
                failures.append("%s: the repair leaves invalid UTF-8: %s"
                                % (rel, exc))
            if fixed != replacement:
                failures.append("%s: the repair did not produce the "
                                "replacement text" % rel)

    # 2. The false-clean case: damaged bytes present, repaired text also
    #    present elsewhere.  The production `is_clean()` must answer NO.
    damaged = b"prefix \xef\xbf\xbd\xef\xbf\xbd suffix"
    repaired = "值".encode("utf-8")
    probe = damaged + b" and elsewhere " + repaired + b" again"
    # The damaged pair here is "two FFFD", and the repaired text sits
    # elsewhere in the file -- exactly the shape that used to be
    # misreported as clean.
    pairs = [(damaged, repaired)]
    if is_clean(probe, pairs):
        failures.append(
            "is_clean() must answer 'damaged' when the damaged bytes are "
            "still present, even if the repaired text also occurs elsewhere "
            "in the file")
    # And the repaired text must NOT be present in the probe as a whole
    # in a way that could be mistaken for the fix.
    try:
        repaired_probe = repair_bytes(probe, pairs)
    except ValueError as exc:
        failures.append("the false-clean probe is ambiguous: %s" % exc)
    else:
        if b"\xef\xbf\xbd" in repaired_probe:
            failures.append(
                "the repair left U+FFFD behind in the false-clean probe")

    if failures:
        print("fix_lost_characters self-test FAILED:")
        for f in failures:
            print("  - %s" % f)
        return 1
    print("fix_lost_characters self-test passed.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="*", default=None,
                    help="files to repair; defaults to the whole table")
    ap.add_argument("--check", action="store_true",
                    help="report the damage without writing it back")
    ap.add_argument("--self-test", action="store_true",
                    help="verify the repair rules against the damage "
                         "they have to undo")
    args = ap.parse_args()

    if args.self_test:
        return _self_test()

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
        if is_clean(raw, REPAIRS[rel]):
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
