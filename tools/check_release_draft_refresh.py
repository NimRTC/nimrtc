#!/usr/bin/env python3
"""check_release_draft_refresh.py -- the draft-refresh failure must be legible.

Why this exists
---------------
`release.yml`'s publish job ends with three steps:

  1. `Draft GitHub Release` -- softprops/action-gh-release creates the
     draft and attaches the assets.
  2. `Refresh the draft release body` -- PATCHes the body onto the draft.
  3. `Surface attestation in Step Summary`.

Step 2 is the awkward one.  The softprops action's behaviour is **always**
to create a *fresh* draft and then delete the duplicate, keeping the older
one.  So a re-run leaves two different objects for the same tag, and step
2's PATCH is what makes the surviving draft's body match what this run
generated.

When step 2 fails, the failure happens **after** the assets are uploaded
and after the draft exists.  So the release **survives** -- but the person
looking at the red run has to work out, from the log, three separate
questions:

  - the body did not refresh -- what happened to the body?
  - which release object is live for the tag -- the one this run created,
    or the older one it kept?
  - are the assets complete, or did the failure also lose them?

That is the state observed at the `v1.3.0` cut (run `45123680856`): the
publish job went red at step 12 with `no draft release found for v1.3.0`,
while the release was published with all fourteen assets attached.  The
release record's `published_at` (`2026-11-23T05:56:20Z`) is **earlier**
than its `created_at` (`2026-11-23T06:21:54Z`) -- the record was deleted
and recreated -- and nothing in the log said so.

What this tool checks
---------------------
The refresh step's failure path must **print** the three things, rather
than leaving them to be inferred:

  1. the refresh did not happen, as a workflow **error annotation** (the
     `::error::` form is what lands in the run's own error summary, so
     it is the first thing a reviewer reads);
  2. which release object is live for the tag;
  3. whether the asset set is complete.

Two things make this check *mean* something rather than merely *match*:

  - it looks at **echo statements**, not at the script's text.  A token
    like `release_id` appearing inside a `gh api` URL is not a report --
    only what the step prints is a report.  (The first version of this
    tool matched the bare token and passed a step that reported nothing;
    its own self-test caught that.)
  - it checks the **order**: an annotation printed *after* the `exit 1`
    never reaches the log, so an annotation that comes too late is as
    good as no annotation.

A checker that only ever says "green" is worthless -- it would stay green
whether or not it still detects the thing it was written for.  So the
self-test builds *synthetic* workflows and asserts the verdict on each:
a refresh step that diagnoses everything is green; one that drops any of
the three is red, and the message says which.

The check is **static**: it reads `release.yml` and the shape of the
refresh step.  It cannot prove the step behaves correctly at run time --
that needs a real release -- but it does pin the *promise* the step makes,
which is the part that silently regresses.

Read-only, deterministic, no build and no network required.

Exit status: 0 = the refresh step's failure path is diagnosable,
1 = at least one thing is missing from it.
"""

import argparse
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

RELEASE_WORKFLOW = ".github/workflows/release.yml"

# The refresh step, by name.  It is the step the issue is about; the
# name is the anchor, because the step's *position* moves whenever
# another step is inserted before it.
REFRESH_STEP_NAME = "Refresh the draft release body"

# The three things the failure path has to say, as (label, pattern).
#
# The patterns are matched against **echo statements only** -- what the
# step prints.  A token inside a `gh api` URL is the script *using* the
# id, not the script *reporting* it.
DIAGNOSIS_REQUIREMENTS = [
    (
        "the refresh did not happen",
        r"::error::",
    ),
    (
        "which release object is live",
        r"release[ _]id",
    ),
    (
        "whether the assets are complete",
        r"asset",
    ),
]


def read(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""


def strip_comments(text: str) -> str:
    """Drop `# ...` comments (to end of line) from a shell script."""
    return re.sub(r"#[^\n]*", "", text)


def extract_step_script(workflow_text: str, step_name: str):
    """The `run:` script of the named step, or None.

    The workflow's YAML is read as text rather than parsed, because the
    guard must run without a YAML dependency and because the shape it
    cares about (a step with a name and a run block) is easy to find
    with a line-anchored scan.
    """
    lines = workflow_text.splitlines()
    for index, line in enumerate(lines):
        if not re.match(r"\s*-\s*name:\s*" + re.escape(step_name) + r"\s*$", line):
            continue
        # Collect until the next step or job boundary.
        body = []
        for follow in lines[index + 1:]:
            if re.match(r"\s*-\s*(name|uses|run):", follow):
                break
            if re.match(r"^\S", follow):
                break
            body.append(follow)
        script = []
        in_run = False
        for entry in body:
            if re.match(r"\s*run:\s*\|", entry):
                in_run = True
                continue
            if re.match(r"\s*run:\s*$", entry):
                in_run = True
                continue
            if re.match(r"\s*\w+:", entry) and not entry.strip().startswith("#"):
                if not re.match(r"\s*-\s", entry):
                    in_run = False
                continue
            if in_run:
                script.append(entry)
        return "\n".join(script)
    return None


def echo_lines(script: str):
    """The `echo ...` statements of a script, in order.

    Only `echo` counts.  `printf`, a here-doc, or a token inside a
    `gh api` URL are all things the script *does* rather than things it
    *reports* -- and the reviewer's only window onto the failure is
    what the step prints.
    """
    out = []
    for line in script.splitlines():
        stripped = line.strip()
        if not stripped.startswith("echo "):
            continue
        out.append(stripped)
    return out


def check_draft_refresh(repo: Path):
    """Return the list of (ok, message) verdicts."""
    results = []

    workflow_path = repo / RELEASE_WORKFLOW
    text = read(workflow_path)
    if not text:
        results.append((False, "%s exists" % RELEASE_WORKFLOW))
        return results
    results.append((True, "%s exists" % RELEASE_WORKFLOW))

    script = extract_step_script(text, REFRESH_STEP_NAME)
    if script is None:
        results.append((False,
                        "release.yml has a step named %r" % REFRESH_STEP_NAME))
        return results
    results.append((True, "release.yml has a step named %r" % REFRESH_STEP_NAME))

    # The step's own script is what the reviewer reads, so the comments
    # around it do not count as diagnostics -- only what the step
    # prints does.
    body = strip_comments(script)
    echoes = echo_lines(body)

    for label, pattern in DIAGNOSIS_REQUIREMENTS:
        if any(re.search(pattern, line, re.I) for line in echoes):
            results.append((True,
                            "the refresh failure path reports %s" % label))
        else:
            results.append((False,
                            "the refresh failure path does NOT report %s "
                            "(a reviewer would have to infer it from the log; "
                            "see %s)" % (label, RELEASE_WORKFLOW)))

    # The annotation has to be *reachable*: an `echo` after the `exit 1`
    # that ends its branch never reaches the log, so an annotation that
    # comes too late is as good as no annotation.
    #
    # Both positions are line numbers in the *same* space -- the
    # script's lines -- because comparing an echo index against an
    # `exit` index would be comparing two different lists.  (The first
    # version of this tool did exactly that, and its own self-test
    # caught it: the ordering check never fired.)
    #
    # The rule is per-annotation, not "before the FIRST exit": a script
    # with several failure branches has one `exit` per branch, so an
    # annotation in the second branch is legitimately *after* the first
    # branch's exit and still perfectly reachable.  What must hold is
    # that every annotation is followed by a **terminating statement**
    # (`exit` or `return`) -- an annotation with nothing terminating
    # after it is either dead code or a branch that forgets to give up.
    #
    # (The first version used "before the first exit" and the second
    # used "any annotation after the first exit"; the second flagged a
    # correct multi-branch script.  The self-test caught both.)
    script_lines = body.splitlines()
    error_indexes = [
        index for index, line in enumerate(script_lines)
        if line.strip().startswith("echo ") and "::error::" in line
    ]
    if not error_indexes:
        # Already reported above as a missing annotation.
        pass
    else:
        unreachable = []
        for index in error_indexes:
            terminated = any(
                re.search(r"\b(exit\s+[1-9]|return\b)", later)
                for later in script_lines[index + 1:])
            if not terminated:
                unreachable.append(index + 1)
        if unreachable:
            results.append((False,
                            "the refresh step annotates its failure with no "
                            "terminating statement after it (an echo after "
                            "`exit 1` never reaches the log); the affected "
                            "line(s) are %s"
                            % ", ".join(str(n) for n in unreachable)))
        else:
            results.append((True,
                            "every failure annotation in the refresh step is "
                            "followed by a terminating statement"))

    # The step must not be the one that fails the job *silently*: a
    # `continue-on-error` on the refresh step would make the failure
    # invisible rather than diagnosable, which is the opposite of what
    # the issue asks for.
    lines = text.splitlines()
    for index, line in enumerate(lines):
        if re.match(r"\s*-\s*name:\s*" + re.escape(REFRESH_STEP_NAME) + r"\s*$",
                    line):
            window = "\n".join(lines[index:index + 12])
            if re.search(r"continue-on-error:\s*true", window):
                results.append((False,
                                "the refresh step must not continue-on-error "
                                "(the failure has to be visible)"))
            else:
                results.append((True,
                                "the refresh step does not continue-on-error"))
            break

    return results


def run_checks(results):
    """Print every check; return the exit code."""
    all_ok = True
    for ok, message in results:
        print("%s %s" % ("PASS" if ok else "FAIL", message))
        if not ok:
            all_ok = False
    if all_ok:
        print("OK -- the draft-refresh failure path is diagnosable")
        return 0
    print("FAIL -- the draft-refresh failure path is not diagnosable",
          file=sys.stderr)
    return 1


# --------------------------------------------------------------------------
# The self-test
# --------------------------------------------------------------------------
#
# A checker that can only say "green" is worthless: it would be green
# forever, whether or not it still detects the thing it was written for.
# So the self-test builds *synthetic* workflows and asserts the verdict
# on each:
#
#   - a refresh step that reports all three things is green;
#   - a step that never annotates its failure is red;
#   - a step that drops the release-id report is red;
#   - a step that drops the asset report is red;
#   - a step that annotates *after* the exit is red;
#   - a step that continues on error is red;
#   - a workflow with no refresh step at all is red.
#
# The workflows are synthetic rather than copies of the real one, so the
# self-test keeps holding whatever the real workflow's wording becomes.
# --------------------------------------------------------------------------
def _write(path: Path, text: str):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def _synthetic_workflow(refresh_body: str, continue_on_error: bool = False) -> str:
    """A workflow with one refresh step whose body is `refresh_body`."""
    coe = "        continue-on-error: true\n" if continue_on_error else ""
    return (
        "name: release\n"
        "on:\n"
        "  push:\n"
        "    tags: ['v*.*.*']\n"
        "jobs:\n"
        "  publish-release:\n"
        "    name: release / publish\n"
        "    runs-on: ubuntu-latest\n"
        "    steps:\n"
        "      - name: Draft GitHub Release\n"
        "        uses: softprops/action-gh-release@v3\n"
        "        with:\n"
        "          draft: true\n"
        "      - name: Refresh the draft release body\n"
        "        shell: bash\n"
        + coe +
        "        run: |\n"
        + refresh_body +
        "      - name: Surface attestation in Step Summary\n"
        "        if: always()\n"
        "        shell: bash\n"
        "        run: |\n"
        "          echo done\n"
    )


GOOD_BODY = """          set -euo pipefail
          release_id="$(gh api "repos/${GITHUB_REPOSITORY}/releases" --jq ".id")"
          if [[ -z "${release_id}" ]]; then
            echo "::error::no draft release found for ${RELEASE_TAG}"
            echo "::error::the release body was NOT refreshed"
            exit 1
          fi
          gh api --method PATCH "repos/${GITHUB_REPOSITORY}/releases/${release_id}" \\
            --input "${payload}" --silent
          echo "[+] refreshed the body of draft release ${release_id}"
          echo "[+] the live release object carries 14 asset(s)"
"""


def self_test(tmp: Path):
    """Assert the checker's verdicts on synthetic workflows."""
    failures = []

    def check(ok, message):
        if not ok:
            failures.append(message)

    counter = [0]

    def verdicts(body, coe=False):
        counter[0] += 1
        root = tmp / ("wf%d" % counter[0])
        _write(root / RELEASE_WORKFLOW, _synthetic_workflow(body, coe))
        return check_draft_refresh(root)

    # 1. A complete failure path is green.
    results = verdicts(GOOD_BODY)
    check(all(ok for ok, _ in results),
          "a complete failure path must be green, but got: %s"
          % [m for ok, m in results if not ok])

    # 2. A step that never annotates its failure is red: the reviewer
    #    would not see it in the workflow's error summary.
    body = GOOD_BODY.replace(
        'echo "::error::no draft release found for ${RELEASE_TAG}"\n', "")
    body = body.replace(
        'echo "::error::the release body was NOT refreshed"\n', "")
    bad = [m for ok, m in verdicts(body) if not ok]
    check(any("the refresh did not happen" in m for m in bad),
          "a step that does not annotate its failure must be red, but got: %s"
          % bad)

    # 3. Dropping the asset report is red: the reviewer could not tell
    #    a body-only failure from a release that lost its bundles.
    body = GOOD_BODY.replace(
        'echo "[+] the live release object carries 14 asset(s)"\n', "")
    bad = [m for ok, m in verdicts(body) if not ok]
    check(any("assets are complete" in m for m in bad),
          "a step that does not report the asset set must be red, but got: %s"
          % bad)

    # 4. Dropping the release-id report is red: the reviewer could not
    #    tell which release object is live.
    body = GOOD_BODY.replace(
        'echo "[+] refreshed the body of draft release ${release_id}"\n', "")
    bad = [m for ok, m in verdicts(body) if not ok]
    check(any("which release object is live" in m for m in bad),
          "a step that does not name the live release object must be red, "
          "but got: %s" % bad)

    # 5. An annotation with nothing terminating after it is red: it is
    #    either dead code (after an `exit`) or a branch that forgets to
    #    give up.
    body = GOOD_BODY.replace(
        'echo "::error::the release body was NOT refreshed"\n', "")
    body = body.replace(
        "            exit 1\n",
        "            exit 1\n"
        '            echo "::error::the release body was NOT refreshed"\n')
    bad = [m for ok, m in verdicts(body) if not ok]
    check(any("terminating statement" in m for m in bad),
          "an annotation that is never reached must be red, but got: %s"
          % bad)

    # 5b. A multi-branch script whose second annotation sits *after* the
    #     first branch's exit is still correct -- each branch has its own
    #     terminating statement.  (A version of this check that compared
    #     every annotation against the FIRST exit flagged this wrongly.)
    body = GOOD_BODY.replace(
        '          echo "[+] refreshed the body of draft release ${release_id}"\n',
        "          if [[ -n \"${release_id}\" ]]; then\n"
        '            echo "::error::a second branch reported a failure"\n'
        "            exit 1\n"
        "          fi\n"
        '          echo "[+] refreshed the body of draft release ${release_id}"\n')
    bad = [m for ok, m in verdicts(body) if not ok]
    check(not any("terminating statement" in m for m in bad),
          "a correctly terminated multi-branch step must not be flagged, "
          "but got: %s" % bad)

    # 6. Continuing on error is red: the failure would be invisible.
    bad = [m for ok, m in verdicts(GOOD_BODY, coe=True) if not ok]
    check(any("continue-on-error" in m for m in bad),
          "a step that continues on error must be red, but got: %s" % bad)

    # 7. A workflow with no refresh step at all is red.
    root = tmp / "norefresh"
    _write(root / RELEASE_WORKFLOW,
           "name: release\njobs:\n  publish:\n    steps:\n"
           "      - name: Draft GitHub Release\n        uses: x@v1\n")
    bad = [m for ok, m in check_draft_refresh(root) if not ok]
    check(any("has a step named" in m for m in bad),
          "a workflow without the refresh step must be red, but got: %s" % bad)

    if failures:
        print("FAIL -- the self-test caught a misclassification:")
        for failure in failures:
            print("  - %s" % failure)
        return 1
    print("PASS -- the self-test confirms every classification.")
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", default=str(REPO), help="repository root")
    parser.add_argument("--self-test", action="store_true",
                        help="check the checker")
    args = parser.parse_args(argv)
    if args.self_test:
        import tempfile
        with tempfile.TemporaryDirectory() as td:
            return self_test(Path(td))
    return run_checks(check_draft_refresh(Path(args.repo)))


# -- 输出编码：必须显式钉死 UTF-8 -----------------------------------------
#
# The tool's output is consumed by a Node acceptance test that decodes it
# as UTF-8, and Python's default stdout encoding on a Chinese Windows host
# is GBK -- so the em-dash in "OK -- ..." would arrive as replacement
# characters and the consumer's regex would not match.
if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
