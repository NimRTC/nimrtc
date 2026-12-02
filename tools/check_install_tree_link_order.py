#!/usr/bin/env python3
"""check_install_tree_link_order.py — slice v1-install-tree-link-order (ADR-041).

Checks that `_nimrtc_module_shorts` in `cmake/NimRTCConfig.cmake.in` is in a
**link order a GNU static linker can actually resolve**.

The background: the installed package config chains the per-module archives
onto one flat link line.  `ld` scans that line LEFT TO RIGHT, in ONE pass:
while scanning archive X it extracts only the members that resolve symbols
which are undefined *at that moment*.  So for every edge

    module A  --target_link_libraries-->  nimrtc::X

the archive X must appear **after** A on the link line.  If X comes first, ld
has already walked past X by the time A's reference to X becomes known, and
the reference stays undefined -> the downstream host fails to link with
`undefined reference to <symbol>'`.

That is exactly what happened in CI: the codec modules (`h264`/`av1`/`h265`/
`vp9`) reference the registry symbols that `plugins` provides, and `plugins`
sat at the *front* of the chain, so `HwCompositeCodec` /
`HwVideoBackendRegistry` were never pulled in.

The tool therefore:

  1. re-derives the module dependency graph from the whole `src/` tree
     (`src/modules/*/`, plus `src/plugins/`, `src/log/` and `src/core/` —
     three archives outside `src/modules/` are on the link line too) and
     the engine's PRIVATE links in `src/engine/CMakeLists.txt`,
  2. parses the order of `_nimrtc_module_shorts` out of the install config,
  3. reports every edge whose provider sits BEFORE its consumer.

Two names are deliberately *not* treated as archives on the link line:
`core` (an OBJECT library whose objects are baked into the other archives)
and `vendor` (a namespace).  `plugins` IS an archive — `src/plugins/` builds
`nimrtc_plugins` — so unlike `check_install_tree_module_closure.py` (which
computes a *closure* and therefore excludes it) it takes part in the order.

`engine` is not in `_nimrtc_module_shorts` either: the config prepends it to
the link line separately, so it always comes first and every module it links
PRIVATE follows it.

The tool reads the repository tree only — no build, no staged install, no
network — and is deterministic: the same tree produces the same output.

Exit status: 0 = the order is linkable, 1 = at least one ordering violation.
"""

import argparse
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

ENGINE_CMAKE = "src/engine/CMakeLists.txt"
MODULES_DIR = "src/modules"
CONFIG_CMAKE = "cmake/NimRTCConfig.cmake.in"

# Names that are not archives on the link line.
NOT_ARCHIVES = frozenset({"core", "vendor", "seam"})

# The engine is prepended to the link line by the config itself, so it always
# comes first and its PRIVATE links are always satisfied.
PRECEDED_BY_CONFIG = frozenset({"engine"})


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def strip_comments(text: str) -> str:
    """Drop `# ...` comments (to end of line) from CMake text."""
    return re.sub(r"#[^\n]*", "", text)


_TLL_RE = re.compile(r"target_link_libraries\s*\(")
_NIMRTC_RE = re.compile(r"nimrtc::([A-Za-z0-9_]+)")


def iter_tll_bodies(text: str):
    """Yield `(target_link_libraries(...)` opener, body) for every call.

    The body ends at the paren balancing the opener, so nested parens do not
    truncate it.  `text` should already have comments stripped — an unbalanced
    paren inside a comment would otherwise throw off the balance scan.
    """
    i = 0
    n = len(text)
    while i < n:
        m = _TLL_RE.search(text, i)
        if not m:
            return
        start = m.end()
        depth = 1
        j = start
        while j < n and depth:
            if text[j] == "(":
                depth += 1
            elif text[j] == ")":
                depth -= 1
            j += 1
        yield m.group(0), text[start : j - 1]
        i = j


def module_tll_deps(repo: Path):
    """Map every `nimrtc_<short>` target to its nimrtc::<short> deps.

    Reads the whole `src/` tree, NOT just `src/modules/`: three archives
    that are on the flat link line live outside that directory --
    `plugins` (src/plugins/), `log` (src/log/) and `registry`
    (src/core/) -- and their edges matter for the order exactly like the
    module edges do.  Missing `registry -> log` and `plugins ->
    video_frame` would leave two real ordering requirements unchecked.

    `src/third_party/` is skipped (the `vendor::` namespace archives are
    chained separately, via their own order manifests) and so is every
    `tests/` subdirectory.
    """
    deps = {}
    for cmake in sorted(repo.glob("src/**/CMakeLists.txt")):
        rel = cmake.relative_to(repo).as_posix()
        if rel.startswith("src/third_party/"):
            continue
        if "/tests/" in rel or rel.endswith("/tests/CMakeLists.txt"):
            continue
        text = strip_comments(read(cmake))
        for opener, body in iter_tll_bodies(text):
            target_m = re.match(r"target_link_libraries\s*\(\s*(nimrtc_[A-Za-z0-9_]+)",
                                opener + body)
            if not target_m:
                continue
            target = target_m.group(1)[len("nimrtc_"):]
            found = {d for d in _NIMRTC_RE.findall(body) if d not in NOT_ARCHIVES}
            deps.setdefault(target, set()).update(found)
    return deps


def engine_private_links(repo: Path):
    """The engine's PRIVATE nimrtc::X links from src/engine/CMakeLists.txt."""
    text = strip_comments(read(repo / ENGINE_CMAKE))
    links = set()
    for opener, body in iter_tll_bodies(text):
        if not re.match(r"target_link_libraries\s*\(\s*nimrtc_engine\b", opener + body):
            continue
        priv_at = body.find("PRIVATE")
        priv = body[priv_at + len("PRIVATE"):] if priv_at >= 0 else body
        links.update(d for d in _NIMRTC_RE.findall(priv) if d not in NOT_ARCHIVES)
    return links


def module_shorts_order(path: Path, var: str):
    """Parse `set(<var> ...)` from a cmake file into an ordered list."""
    text = read(path)
    m = re.search(r"set\(" + re.escape(var) + r"(.*?)\n\s*\)", text, re.S)
    if not m:
        return None
    body = strip_comments(m.group(1))
    return re.findall(r"[A-Za-z0-9_]+", body)


def check_order(repo: Path):
    """Return a list of (ok, message) results for the link order."""
    results = []

    order = module_shorts_order(repo / CONFIG_CMAKE, "_nimrtc_module_shorts")
    if order is None:
        return [(False, f"config source: _nimrtc_module_shorts parseable "
                       f"({CONFIG_CMAKE})")]

    results.append((True, f"link order parsed: {len(order)} module archives"))

    dupes = sorted({n for n in order if order.count(n) > 1})
    if dupes:
        results.append((False, "duplicate entries in _nimrtc_module_shorts: "
                               + " ".join(dupes)))

    deps = module_tll_deps(repo)
    pos = {n: i for i, n in enumerate(order)}

    # The engine is prepended by the config, so it is always first.
    deps["engine"] = engine_private_links(repo)

    violations = []
    for consumer in sorted(deps):
        if consumer not in pos:
            continue
        for provider in sorted(deps[consumer]):
            if provider not in pos:
                continue
            if pos[provider] < pos[consumer]:
                violations.append((consumer, pos[consumer], provider, pos[provider]))

    for consumer, cpos, provider, ppos in violations:
        results.append((False,
                        f"link order: '{consumer}' (pos {cpos}) links "
                        f"nimrtc::{provider} (pos {ppos}) but the provider "
                        f"comes FIRST — GNU ld scans left-to-right in one "
                        f"pass, so the provider must come AFTER the consumer"))

    if not violations:
        results.append((True,
                        "link order: every module's nimrtc:: dependencies "
                        "appear after it"))

    # A module that is on the link line but whose own deps are missing from
    # the chain would be a closure gap; that is the closure tool's job.
    chained = set(order)
    for consumer in sorted(deps):
        if consumer in chained:
            for provider in sorted(deps[consumer]):
                if provider not in chained:
                    results.append((False,
                                    f"link order: '{consumer}' links "
                                    f"nimrtc::{provider} but '{provider}' is "
                                    f"not on the link line at all"))

    return results


def run_checks(results):
    """Print every check; return exit code."""
    all_ok = True
    for ok, msg in results:
        tag = "PASS" if ok else "FAIL"
        if not ok:
            all_ok = False
        print(f"{tag} {msg}")
    if all_ok:
        print("OK — the flat archive chain is in a linkable order")
        return 0
    print("FAIL — the flat archive chain is not in a linkable order",
          file=sys.stderr)
    return 1


def _write(path: Path, text: str):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def _synthetic_tree(root: Path, *, order=(), modules=()):
    """Build a minimal tree the checker can read.

    `order` names the archives the config chains, in the order it chains
    them.  `modules` names `(target, dependency)` pairs, i.e. the module
    graph the checker re-derives.
    """
    _write(root / "cmake" / "NimRTCConfig.cmake.in",
           "set(_nimrtc_module_shorts\n%s\n)\n" % "\n".join(order))
    _write(root / "src" / "engine" / "CMakeLists.txt",
           "add_library(nimrtc_engine STATIC src/engine.cpp)\n")
    for target, dep in modules:
        d = root / "src" / "modules" / target / "CMakeLists.txt"
        d.parent.mkdir(parents=True, exist_ok=True)
        body = "add_library(nimrtc_%s STATIC src/a.cpp)\n" % target
        if dep is not None:
            body += ("target_link_libraries(nimrtc_%s PRIVATE nimrtc::%s)\n"
                     % (target, dep))
        _write(d, body)
    return root

def self_test(tmp: Path):
    """Assert the checker's verdicts on synthetic trees."""
    failures = []

    def check(ok, msg):
        if not ok:
            failures.append(msg)

    # 1. A correctly ordered tree is green.
    tree = _synthetic_tree(tmp / "good",
                           order=["a", "b"],
                           modules=[("a", "b")])
    results = check_order(tree)
    check(all(ok for ok, _ in results),
          "a correctly ordered tree must be green, but got: %s"
          % [m for ok, m in results if not ok])

    # 2. A provider placed BEFORE its consumer is red.  This is the exact
    #    defect the CI link failed on: `plugins` sat at the front of the
    #    chain while the codec modules that reference its registry
    #    symbols sat behind it.
    tree = _synthetic_tree(tmp / "bad",
                           order=["b", "a"],
                           modules=[("a", "b")])
    bad = [m for ok, m in check_order(tree) if not ok]
    check(bool(bad), "a provider that comes before its consumer must be red")
    check(any("nimrtc::b" in m and "'a'" in m for m in bad),
          "the failure must name both the consumer and the provider, "
          "but got: %s" % bad)

    # 3. The failure names the provider that must move.
    tree = _synthetic_tree(tmp / "named",
                           order=["b", "a"],
                           modules=[("a", "b")])
    bad = [m for ok, m in check_order(tree) if not ok]
    check(any("after the consumer" in m.lower() for m in bad),
          "the failure must say the provider must come AFTER the "
          "consumer, but got: %s" % bad)

    # 4. A duplicate entry is red.
    tree = _synthetic_tree(tmp / "dupe", order=["a", "a"], modules=[])
    bad = [m for ok, m in check_order(tree) if not ok]
    check(any("duplicate" in m for m in bad),
          "a duplicate archive must be red, but got: %s" % bad)

    # 5. A module on the link line whose dependency is not on the link
    #    line at all is red (a closure gap, surfaced by the order too).
    tree = _synthetic_tree(tmp / "absent",
                           order=["a"],
                           modules=[("a", "b")])
    bad = [m for ok, m in check_order(tree) if not ok]
    check(any("not on the link line" in m for m in bad),
          "a dependency that is absent from the link line must be red, "
          "but got: %s" % bad)

    # 6. An unrelated module ordering does not produce a false alarm:
    #    two modules with no edge between them may appear in any order.
    tree = _synthetic_tree(tmp / "unrelated",
                           order=["a", "b"],
                           modules=[("a", None)])
    results = check_order(tree)
    check(all(ok for ok, _ in results),
          "unrelated modules must not be flagged, but got: %s"
          % [m for ok, m in results if not ok])

    if failures:
        print("FAIL -- the self-test caught a misclassification:")
        for f in failures:
            print("  - %s" % f)
        return 1
    print("PASS -- the self-test confirms every classification.")
    return 0


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", default=str(REPO), help="repository root")
    ap.add_argument("--self-test", action="store_true",
                    help="run the self-test on synthetic trees and exit")
    args = ap.parse_args(argv)
    if args.self_test:
        import tempfile
        with tempfile.TemporaryDirectory() as td:
            return self_test(Path(td))
    return run_checks(check_order(Path(args.repo)))


# ── 输出编码：必须显式钉死 UTF-8 ───────────────────────────────────────
#
# 与 check_install_tree_module_closure.py 同理：Python 的 stdout 编码跟随
# 系统 locale（中文 Windows 上是 gbk/cp936），em-dash 会被写成 GBK 字节，
# 消费方按 UTF-8 解码就变成替换字符，正则匹配不上 —— 人看着正常，机器判红。
#
# 只改编码，不改判定逻辑。
if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
