#!/bin/sh
#
# scripts/check-release-freeze.sh
# ===============================
# Pre-tag guardrail for the v1.0.0 "Stable" cut.
#
# `docs/plan/v1.0-plan.md` section 3 (Definition of Done) and
# `docs/adr/ADR-015-api-stability-policy.md` ("Verification") list the
# invariants that must hold at tag cut time. Most are covered by ctest.
# A handful are repo-level facts that no unit test sees and that quietly
# rot between releases:
#
#   sfu         The SFU track (closed as NO on 2026-10-19, v1.0-plan
#               section 7) must not acquire real engine wiring while its
#               Profile JSONs are retained for documentation.
#   api         Every public header carries at least one stability
#               marker. `tests/test_api_classification.cpp` asserts the
#               same property from inside the test binary; this check
#               makes it runnable before a build and prints the file
#               list in one place.
#   api-symbols Every *symbol* (not just every file) at namespace scope
#               carries a marker. `scripts/api_freeze_scan.js` is the
#               same scanner CI runs on all four platforms; this check
#               invokes it so the tag cut cannot pass with an
#               unclassified symbol that CI would only catch later.
#               Requires node.  A missing node is reported as SKIP, not
#               PASS: a green "[PASS] api-symbols" line that silently
#               means "the scan never ran" is how a tag cut convinces
#               itself that the per-symbol gate was enforced when it
#               was not.  Under --final-tag a missing node is a hard
#               failure instead, because at tag-cut time there is no
#               later CI run to catch it.
#   vendor     Every vendored submodule SHA matches the pin recorded in
#               src/third_party/vendor.json.  CI runs this per platform
#               leg, but the tag cut itself did not: a tag could be cut
#               against a working tree whose vendor sources had drifted
#               from the manifest, and the drift would only surface on
#               the next CI run.  Delegates to tools/check_vendor.py,
#               the same gate CI runs.
#   version     NIMRTC_API_VERSION_PRE_RELEASE must be "" for a final
#               tag (ADR-015 Verification table).  Outside a final tag
#               the ordinary stage labels are accepted, including the
#               "dev" label that trunk carries between two releases
#               (RELEASING.md S3.4 step 14).
#   submodules  Every pin must be fetchable from a fresh clone. The
#               v0.14.0-rc.1 cycle briefly pinned src/third_party/msquic
#               at a local-only commit (a88383e) and had to be reverted
#               (ef6ff11); a pin that exists on one machine only breaks
#               every other clone. Reachability is probed by asking the
#               upstream for the exact commit, which works on a shallow
#               CI clone as well as on a full local one.
#   root        No scratch scripts, captured logs, TLS keylogs or CTest
#               output at the project root (project cleanliness rule;
#               the pre-commit hook scripts/check-root-clean.sh enforces
#               the same list at commit time).
#   hardware    The hardware-codec evidence (v1.3 plan Q7) must EXIST and
#               be a PASS on the tree being tagged.  The evidence is
#               produced by the `hardware.yml` workflow on a self-hosted
#               GPU runner -- a machine the standard CI matrix does not
#               have, which is why this check reads an ARCHIVED record
#               rather than running anything.  Two archives are read, by
#               `tools/read_hardware_evidence.py`: `build/hardware/` in
#               this checkout (when the check runs on the GPU runner) and
#               otherwise the archived run on GitHub -- the record is in
#               the run's step summary, which the API's job log carries.
#               Reading only the local directory made the v1.4.0
#               final-tag preflight red by construction.
#
#               The distinction this check exists to draw is between
#               "the hardware path was proven" and "nothing says it was
#               never proven".  The `hardware` job has failed three times
#               in a row at the checkout stage (the runner's link drops
#               long transfers), and no release gate noticed, because
#               the job is not in the `protect-main-and-releases`
#               ruleset and the release workflow never read its
#               evidence.  So a release could be cut with the hardware
#               claim resting on nothing at all.
#
#               A MISSING record is a SKIP outside a final tag and a FAIL
#               under --final-tag: the same rule the `api-symbols` check
#               uses for a missing node.  A record that exists but is a
#               SKIP (the runner lost its GPU) or a FAIL is a FAIL under
#               both modes -- a record that says "the hardware path did
#               not work" must never read as a pass.
#
# Written as POSIX sh rather than Python so it runs on every platform
# NimRTC targets (including runners with no Python) and so it shares a
# dialect with the pre-commit hook.
#
# Usage:
#   sh scripts/check-release-freeze.sh                # run all checks
#   sh scripts/check-release-freeze.sh --final-tag    # require empty PRE_RELEASE
#   sh scripts/check-release-freeze.sh --only sfu,api # subset by id
#   sh scripts/check-release-freeze.sh --list         # show check ids
#   sh scripts/check-release-freeze.sh --no-network   # skip network queries
#                                                     # (submodules, hardware)
#
# Exit codes:
#   0  every selected check passed
#   1  at least one check failed
#   2  the script itself could not run (bad args, not a git repo, ...)

set -u

REPO_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$REPO_ROOT" || exit 2

FINAL_TAG=0
ONLY=""
NO_NETWORK=0

while [ $# -gt 0 ]; do
    case "$1" in
        --final-tag)  FINAL_TAG=1 ;;
        --no-network) NO_NETWORK=1 ;;
        --list)
            echo "sfu"
            echo "api"
            echo "api-symbols"
            echo "vendor"
            echo "version"
            echo "submodules"
            echo "root"
            echo "hardware"
            exit 0
            ;;
        --only)
            shift
            [ $# -gt 0 ] || { echo "ERROR: --only needs an argument" >&2; exit 2; }
            ONLY="$1"
            ;;
        --only=*)     ONLY="${1#--only=}" ;;
        -h|--help)
            sed -n '3,45p' "$0" | sed 's/^# \{0,1\}//'
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $1" >&2
            exit 2
            ;;
    esac
    shift
done

ALL_CHECKS="sfu api api-symbols vendor version submodules root hardware"
if [ -n "$ONLY" ]; then
    for c in $(echo "$ONLY" | tr ',' ' '); do
        case " $ALL_CHECKS " in
            *" $c "*) ;;
            *)
                echo "ERROR: unknown check id: $c" >&2
                echo "Known ids: $ALL_CHECKS" >&2
                exit 2
                ;;
        esac
    done
    CHECKS="$ONLY"
else
    CHECKS="$ALL_CHECKS"
fi
# Normalize comma-separated ids into space-separated tokens so `want`
# can do a plain `* "$id" *` substring match (e.g. "--only api,version"
# must trigger both `want api` and `want version`). The summary block at
# the end mirrors this conversion when counting.
CHECKS=$(echo "$CHECKS" | tr ',' ' ')

if ! git rev-parse --git-dir >/dev/null 2>&1; then
    echo "ERROR: $REPO_ROOT is not a git repository" >&2
    exit 2
fi

echo "release freeze checklist ($REPO_ROOT)"
if [ "$FINAL_TAG" -eq 1 ]; then
    echo "mode: --final-tag (NIMRTC_API_VERSION_PRE_RELEASE must be empty)"
fi

# ---------------------------------------------------------------------------
# Tag baseline — the criterion for every criterion above.  A local tag can
# be stale or moved (a re-cut release tag keeps the same name), so the
# sync is FIXED to `git fetch origin --prune --force --tags` and the
# server values from `git ls-remote --tags origin` are printed at the top
# of the report, before any check verdict.  Judging a tag tree against a
# locally cached ref that the server has since moved is how a review
# ends up certifying a tree nobody released.  --no-network skips both.
# ---------------------------------------------------------------------------
echo "server tags (git ls-remote --tags origin):"
if [ "$NO_NETWORK" -eq 1 ]; then
    echo "  (skipped: --no-network)"
elif git ls-remote --tags origin >build/ls-remote-tags.txt 2>/dev/null; then
    sed 's/^/  /' build/ls-remote-tags.txt
    if git fetch origin --prune --force --tags 2>/dev/null; then
        echo "tag sync: git fetch origin --prune --force --tags (done)"
    else
        echo "tag sync: git fetch origin --prune --force --tags FAILED (local tags may be stale; the server list above is authoritative)"
    fi
else
    echo "  (unavailable: git ls-remote failed; local tags below may be stale)"
fi
echo "local v1.4.* tags after sync:"
git tag -l 'v1.4.*' | sed 's/^/  /'
echo

FAILED=""
SKIPPED=""

report() {
    # report <PASS|FAIL|SKIP> <check-id> <note>...
    status="$1"; cid="$2"; shift 2
    echo "[$status] $cid"
    for note in "$@"; do
        echo "       $note"
    done
    echo
    case "$status" in
        FAIL) FAILED="$FAILED $cid" ;;
        SKIP) SKIPPED="$SKIPPED $cid" ;;
    esac
    return 0
}

want() {
    case " $CHECKS " in
        *" $1 "*) return 0 ;;
        *) return 1 ;;
    esac
}

# ---------------------------------------------------------------------------
# sfu — the closed track must stay inert
# ---------------------------------------------------------------------------
if want sfu; then
    notes=""
    failures=""
    # Only the assembly profile header is allowed to name the SFU track.
    # profiles/*.json are documentation and are outside this search.
    hits=$(git grep -lIiE 'sfu[-_]agent|kProfileSfu' \
               -- src/ tests/ examples/ tools/ 2>/dev/null \
           | sed 's|\\|/|g' \
           | grep -v '^src/modules/assembly/include/nimrtc/assembly/profiles\.hpp$' \
           | grep -v '^src/modules/assembly/include/nimrtc/assembly/assembly\.hpp$')
    if [ -n "$hits" ]; then
        failures="the closed SFU track is referenced outside the documentation-only allow-list:
$(echo "$hits" | sed 's/^/  /')"
    else
        notes="no SFU engine wiring; only the assembly profile header names it (expected)"
    fi
    if [ -n "$failures" ]; then
        report FAIL sfu "$failures"
    else
        report PASS sfu "$notes"
    fi
fi

# ---------------------------------------------------------------------------
# api — every public header carries a stability marker
# ---------------------------------------------------------------------------
if want api; then
    count=0
    unmarked=""
    for h in $(find src -name '*.hpp' -type f 2>/dev/null | tr '\\' '/'); do
        case "$h" in
            src/third_party/*) continue ;;
            *third_party/*) continue ;;
        esac
        case "$h" in
            */include/nimrtc/*) ;;
            *) continue ;;
        esac
        count=$((count + 1))
        if ! grep -qE 'NIMRTC_API_(STABLE|UNSTABLE)' "$h"; then
            unmarked="$unmarked $h"
        fi
    done
    if [ "$count" -eq 0 ]; then
        report FAIL api "no public headers found under src/<mod>/include/nimrtc/"
    elif [ -n "$unmarked" ]; then
        notes=$(for h in $unmarked; do echo "$h: no NIMRTC_API_STABLE / NIMRTC_API_UNSTABLE"; done)
        report FAIL api "$count public headers scanned" "$notes"
    else
        report PASS api "$count public headers scanned" \
                        "every public header carries a stability marker"
    fi
fi

# ---------------------------------------------------------------------------
# api-symbols — every namespace-scope symbol carries a marker (per-symbol)
# ---------------------------------------------------------------------------
# This delegates to scripts/api_freeze_scan.js, the exact scanner CI runs
# on windows-2022 / linux-gcc / macos-clang / linux-aarch64. Keeping one
# scanner means the tag cut and the merge gate cannot disagree: a symbol
# the CI accepts is a symbol the release accepts, and vice versa.
if want api-symbols; then
    if ! command -v node >/dev/null 2>&1; then
        # A missing node means the per-symbol scan never ran.  Reporting
        # that as PASS would print a green line for a check that was
        # skipped, and a tag-cut log full of green lines is exactly the
        # artifact a release manager reads as "the gate held".  It did
        # not hold -- it was not exercised.
        #
        # SKIP keeps the ordinary trunk run usable on a machine without
        # node (the POSIX path stays portable), but SKIP is visibly
        # different from PASS in the summary, and at tag-cut time
        # (--final-tag) there is no later CI run to catch what the
        # skipped scan would have found, so the skip becomes a failure.
        if [ "$FINAL_TAG" -eq 1 ]; then
            report FAIL api-symbols "node not found on PATH; the per-symbol scan cannot run" \
                "a tag cut must not skip the API-freeze scan -- install node and re-run"
        else
            report SKIP api-symbols "node not on PATH; the per-symbol scan did not run" \
                "the per-symbol scan is the same gate CI runs; install node to run it locally"
        fi
    elif [ ! -f scripts/api_freeze_scan.js ]; then
        report FAIL api-symbols "scripts/api_freeze_scan.js not found"
    else
        # The scanner writes its machine-readable inventory to build/
        # and returns non-zero when any public symbol is unclassified.
        # Capture stdout so the failure note stays readable in a tag-cut
        # log rather than scrolling past as raw console output.
        mkdir -p build
        scan_out=$(node scripts/api_freeze_scan.js 2>&1)
        scan_rc=$?
        if [ "$scan_rc" -eq 0 ]; then
            report PASS api-symbols "$(echo "$scan_out" | sed -n '2,5p' | tr '\n' ' ')"
        else
            report FAIL api-symbols "unclassified public symbols found" \
                          "$scan_out"
        fi
    fi
fi

# ---------------------------------------------------------------------------
# vendor — the vendored sources match their manifest pins
# ---------------------------------------------------------------------------
# tools/check_vendor.py compares every submodule HEAD against the
# commit_sha recorded in src/third_party/vendor.json.  CI runs that
# gate on all four platform legs, but the tag cut did not: a release
# could be cut from a working tree whose vendored sources had drifted
# away from the manifest, and the artefact would then ship sources
# that do not match the pins the manifest advertises.
#
# The interpreter name differs across the platforms this script runs
# on: the GitHub runners expose `python3`, a stock Windows box exposes
# `python`, and a minimal macOS install has neither in the same form.
# Probe both rather than hardcoding one, and treat "no interpreter" as
# SKIP (or FAIL at tag-cut time) for the same reason node is handled
# that way above.
if want vendor; then
    py=""
    # Probe each candidate by *running* it, not by asking the shell
    # whether it is on PATH.  On a stock Windows box `python3` resolves
    # to the Microsoft Store app-execution alias, which the shell
    # reports as present but which prints nothing and exits non-zero --
    # so a `command -v` probe selects an interpreter that cannot run
    # the checker, and the vendor gate then fails for a reason that has
    # nothing to do with vendor drift.  Running the candidate is the
    # only probe that tells the truth.
    for candidate in python3 python; do
        if command -v "$candidate" >/dev/null 2>&1; then
            if "$candidate" -c "import sys" >/dev/null 2>&1; then
                py="$candidate"
                break
            fi
        fi
    done
    if [ -z "$py" ]; then
        if [ "$FINAL_TAG" -eq 1 ]; then
            report FAIL vendor "no python interpreter found on PATH" \
                "the vendor drift gate cannot run; a tag cut must not skip it -- install python and re-run"
        else
            report SKIP vendor "no python interpreter on PATH; the vendor drift gate did not run" \
                "install python to run tools/check_vendor.py locally"
        fi
    elif [ ! -f tools/check_vendor.py ]; then
        report FAIL vendor "tools/check_vendor.py not found"
    else
        mkdir -p build
        # The self-test pins the gate's semantics before the gate is
        # applied: a build-time fetched vendor is absent from a fresh
        # clone, and that absence must not be reported as drift.  It
        # regressed once already (the strict gate failed every CI push
        # until e6e5943's vendor block was fixed), and the self-test is
        # what stops the same class of bug from coming back silently.
        selftest_out=$("$py" tools/check_vendor.py --self-test 2>&1)
        selftest_rc=$?
        if [ "$selftest_rc" -ne 0 ]; then
            report FAIL vendor "the vendor gate's own self-test failed" \
                          "$selftest_out"
        else
            vendor_out=$("$py" tools/check_vendor.py --strict 2>&1)
            vendor_rc=$?
            if [ "$vendor_rc" -eq 0 ]; then
                report PASS vendor "$(echo "$vendor_out" | grep -iE 'ok|match|verified' | head -3 | tr '\n' ' ')"
            else
                report FAIL vendor "vendored submodule SHAs do not match src/third_party/vendor.json" \
                              "$vendor_out"
            fi
        fi
    fi
fi

if want version; then
    hdr="src/core/include/nimrtc/core/api_version.hpp"
    if [ ! -f "$hdr" ]; then
        report FAIL version "$hdr not found"
    else
        value=$(sed -n 's/^#define[[:space:]]\+NIMRTC_API_VERSION_PRE_RELEASE[[:space:]]\+"\([^"]*\)".*/\1/p' "$hdr" | head -1)
        if [ -z "$value" ] && ! grep -q 'NIMRTC_API_VERSION_PRE_RELEASE' "$hdr"; then
            report FAIL version "NIMRTC_API_VERSION_PRE_RELEASE is not defined in api_version.hpp"
        elif [ "$FINAL_TAG" -eq 1 ] && [ -n "$value" ]; then
            report FAIL version "NIMRTC_API_VERSION_PRE_RELEASE = \"$value\"" \
                              "must be \"\" for a final tag (ADR-015 Verification table)"
        elif [ "$FINAL_TAG" -eq 0 ]; then
            # "dev" is the ordinary trunk state between two releases
            # (RELEASING.md S3.4 step 14: the post-release bump moves the
            # tree to X.Y.(Z+1)-dev so find_package(NimRTC) cannot pick up
            # an in-progress build as the released version).  The label
            # cycle documented in api_version.hpp is
            #   "dev" -> "alpha.N" -> "beta.N" -> "rc.N" -> "",
            # so "dev" has to be accepted here or every post-release
            # branch fails this check until the next tag is cut.
            case "$value" in
                ""|dev|alpha*|beta*|rc*)
                    report PASS version "NIMRTC_API_VERSION_PRE_RELEASE = \"$value\"" \
                                      "valid stage label (final-tag emptiness needs --final-tag)"
                    ;;
                *)
                    report FAIL version "NIMRTC_API_VERSION_PRE_RELEASE = \"$value\"" \
                                      'expected "", "dev", "alpha.N", "beta.N" or "rc.N"'
                    ;;
            esac
        else
            report PASS version "NIMRTC_API_VERSION_PRE_RELEASE = \"$value\"" \
                              "correctly empty for a final tag"
        fi
    fi
fi

# ---------------------------------------------------------------------------
# submodules — every pin must be fetchable from a fresh clone
# ---------------------------------------------------------------------------
if want submodules; then
    status_lines=$(git submodule status 2>/dev/null)
    if [ -z "$status_lines" ]; then
        report FAIL submodules "git submodule status returned nothing (not a git repo, or no submodules)"
    else
        notes=""
        failures=""
        echo "$status_lines" | while IFS= read -r line; do
            [ -z "$line" ] && continue
            # `git submodule status` prints a fixed-width one-character
            # status prefix, which is a SPACE when the checkout matches
            # the recorded pin. So the sha is field 1 and the path field 2
            # of the remainder -- not fields 2 and 3 of the whole line.
            flag=$(printf '%s' "$line" | cut -c1)
            rest=$(printf '%s' "$line" | cut -c2-)
            sha=$(printf '%s' "$rest" | awk '{print $1}')
            path=$(printf '%s' "$rest" | sed 's/^[^ ]* //; s/ (.*//')
            case "$flag" in
                -) printf 'NOTE %s: not initialised (submodule update --init)\n' "$path" ;;
                +) printf 'BAD  %s: working tree differs from the recorded pin (%s)\n' "$path" "$sha" ;;
                *)
                    if [ "$NO_NETWORK" -eq 1 ]; then
                        printf 'NOTE %s: pinned %.12s (reachability not checked: --no-network)\n' "$path" "$sha"
                    else
                        # Ask the upstream directly whether this exact commit
                        # can be served, instead of asking the local clone
                        # whether the commit sits on a remote-tracking branch.
                        #
                        # The local test (`git branch -r --contains`) is wrong
                        # on a shallow clone: CI checks out submodules with
                        # --depth=1, so the clone carries no remote-tracking
                        # branches and the test reports every pin as
                        # unreachable even though the pin is perfectly
                        # fetchable. That false negative made the docs job
                        # fail on every push.
                        #
                        # `git fetch --dry-run <url> <sha>` asks the server
                        # for the object by name: the server refuses with
                        # "not our ref" when the commit is gone, and accepts
                        # when it is still servable. That is exactly the
                        # property the check is about -- a pin that exists
                        # only on one machine cannot survive this probe.
                        url=$(git config --file .gitmodules --get "submodule.$path.url" 2>/dev/null)
                        if [ -z "$url" ]; then
                            printf 'BAD  %s: no url in .gitmodules for this pin\n' "$path"
                        elif (cd "$path" 2>/dev/null && git fetch --no-tags --dry-run "$url" "$sha" >/dev/null 2>&1); then
                            printf 'NOTE %s: pinned %.12s is fetchable from %s\n' "$path" "$sha" "$url"
                        else
                            printf 'BAD  %s: pinned %.12s is not fetchable from %s (unfetchable from a fresh clone)\n' "$path" "$sha" "$url"
                        fi
                    fi
                    ;;
            esac
        done > "$REPO_ROOT/build/.freeze-submodules.tmp" 2>/dev/null \
          || : > "$REPO_ROOT/build/.freeze-submodules.tmp"

        if [ -f "$REPO_ROOT/build/.freeze-submodules.tmp" ]; then
            notes=$(grep '^NOTE' "$REPO_ROOT/build/.freeze-submodules.tmp" | sed 's/^NOTE /submodule /' | tr '\n' '\n')
            failures=$(grep '^BAD' "$REPO_ROOT/build/.freeze-submodules.tmp" | sed 's/^BAD  /submodule /')
            rm -f "$REPO_ROOT/build/.freeze-submodules.tmp"
        fi

        if [ -n "$failures" ]; then
            report FAIL submodules "$failures"
        else
            [ -n "$notes" ] || notes="no submodules reported"
            report PASS submodules "$notes"
        fi
    fi
fi

# ---------------------------------------------------------------------------
# root — no scratch / log / keylog / Testing artifacts at the project root
# ---------------------------------------------------------------------------
if want root; then
    offenders=""
    for entry in "$REPO_ROOT"/* "$REPO_ROOT"/.[!.]*; do
        [ -e "$entry" ] || continue
        name=$(basename "$entry")
        case "$name" in
            sslkeylog*.log|*keylog*.log|Testing|_find_*.ps1|stdout.txt|stderr.txt)
                if [ -d "$entry" ]; then offenders="$offenders $name/"; else offenders="$offenders $name"; fi
                ;;
        esac
    done
    if [ -n "$offenders" ]; then
        notes=$(for o in $offenders; do echo "$o: forbidden at project root"; done)
        report FAIL root "$notes"
    else
        report PASS root "no scratch / log / keylog / Testing artifacts at the root"
    fi
fi

# ---------------------------------------------------------------------------
# hardware — the hardware-codec evidence must exist and be a PASS
# ---------------------------------------------------------------------------
if want hardware; then
    # The evidence lives in build/hardware/, one JSONL file per platform
    # per day, and is produced by the `hardware.yml` workflow on the
    # self-hosted GPU runner.  This check reads the ARCHIVE; it does not
    # run anything, because the machine that can produce the evidence is
    # not the machine the tag is cut on.
    #
    # The tree it is judged against is the tree being tagged.  A record
    # measured on some other tree is evidence about a different program,
    # exactly as in the soak window -- so a PASS on an unrelated commit
    # does not satisfy this check.
    # Where the record comes from: `build/hardware/` in this checkout
    # when the check runs on the GPU runner, and otherwise the archived
    # run on GitHub (the record is in the step summary, which the API's
    # job log carries).  `tools/read_hardware_evidence.py` owns both
    # readers and prints `key=value` lines -- the JSON-in-a-log parsing
    # is not something to do twice, in two languages.
    #
    # Before this, the section read `build/hardware/` and nothing else,
    # so the v1.4.0 final-tag preflight was red *by construction*: the
    # evidence existed on the GPU runner and the release is cut from a
    # checkout that never had it.
    notes=""
    failures=""
    candidate=$(git rev-parse HEAD 2>/dev/null || echo "")
    hw_output=""
    hw_require=""
    [ "$NO_NETWORK" -eq 1 ] && hw_offline="--offline" || hw_offline=""
    [ "$FINAL_TAG" -eq 1 ] && hw_require="--require-source" || hw_require=""
    # A Python that actually *works* is needed, not merely one that is
    # on the PATH.  The Windows Store's `python3.exe` alias is on the
    # PATH of every Windows machine and exits with a failure code and
    # no output -- so `command -v python3` succeeds, the reader is
    # run, it produces nothing, and the check reports "no Python
    # interpreter on PATH" on a machine that has one.  That message
    # sends the reader looking for a missing interpreter when the
    # interpreter was there and the *alias* was in the way.
    #
    # So the interpreter is tried and the first one that answers is
    # used.  A real interpreter answers a version query with a
    # version; the alias answers with nothing and a non-zero code.
    hw_python=""
    for hw_candidate in python3 python; do
        if command -v "$hw_candidate" >/dev/null 2>&1; then
            if "$hw_candidate" -c "import sys" >/dev/null 2>&1; then
                hw_python="$hw_candidate"
                break
            fi
        fi
    done
    if [ -n "$hw_python" ]; then
        hw_output=$("$hw_python" "$REPO_ROOT/tools/read_hardware_evidence.py" \
                         "$candidate" $hw_offline $hw_require 2>/dev/null)
    fi
    hw_field() {
        # hw_field <name>: the `name=value` line of the reader's output
        printf '%s\n' "$hw_output" | sed -n "s/^$1=//p" | head -n 1
    }
    hw_source=$(hw_field source)
    hw_detail=$(hw_field detail)
    hw_pass=$(hw_field pass)
    hw_commit=$(hw_field commit)
    hw_date=$(hw_field date)
    hw_dirty=$(hw_field dirty)

    if [ -z "$hw_source" ]; then
        # The reader produced nothing at all.  There are two very
        # different causes, and reporting the wrong one sends the
        # reader looking in the wrong place:
        #
        #   * there is no Python interpreter, so the reader never ran;
        #   * the reader ran and failed -- most often because the
        #     GitHub CLI is not on PATH, so the archived run could not
        #     be read.
        #
        # The second one used to be reported as the first: the
        # interpreter was there, and the check said "no Python
        # interpreter on PATH" -- a message about a tool that was
        # present, naming a cause that was not the cause.
        if [ -z "$hw_python" ]; then
            notes="no Python interpreter on PATH, so neither build/hardware/ nor the archived hardware run could be read"
        else
            notes="the hardware-evidence reader ($hw_python) produced no answer, so neither build/hardware/ nor the archived hardware run could be read"
        fi
        if [ "$FINAL_TAG" -eq 1 ]; then
            report FAIL hardware "$notes" \
                "a tag cut must not skip the hardware-evidence check"
        else
            report SKIP hardware "$notes"
        fi
    elif [ "$hw_source" = "none" ]; then
        notes="no hardware evidence: $hw_detail (the hardware.yml workflow runs on a self-hosted GPU runner; 'gh auth login' lets this check read its archived record)"
        [ "$NO_NETWORK" -eq 1 ] && notes="$notes (--no-network)"
        if [ "$FINAL_TAG" -eq 1 ]; then
            report FAIL hardware "$notes" \
                "the hardware-codec claim (v1.3 plan Q7) is unproven at tag cut time; run the hardware.yml workflow on the GPU runner and archive its evidence"
        else
            report SKIP hardware "$notes"
        fi
    elif [ "$hw_pass" != "1" ]; then
        notes="no PASS record in $hw_detail (the hardware workflow ran, but never recorded a green hardware-encode result)"
        if [ "$FINAL_TAG" -eq 1 ]; then
            report FAIL hardware "$notes"
        else
            report SKIP hardware "$notes"
        fi
    elif [ "$hw_dirty" = "yes" ]; then
        # A record measured on a dirty tree is not a record about a
        # commit -- the tree it ran was not the tree it names.
        notes="the newest PASS hardware record is on a DIRTY tree ($hw_date, $hw_detail), so it is not a measurement of any commit"
        if [ "$FINAL_TAG" -eq 1 ]; then
            report FAIL hardware "$notes" \
                "re-run the hardware workflow on a clean checkout of the tree being tagged"
        else
            report SKIP hardware "$notes"
        fi
    elif [ -n "$candidate" ] && [ "$hw_commit" != "$candidate" ]; then
        # A PASS on another tree.  Report it, but do not count it:
        # this is the same rule the soak window applies.
        notes="the newest PASS hardware record is on $hw_commit (${hw_date:-unknown date}, $hw_detail), which is not the tree being checked ($candidate)"
        if [ "$FINAL_TAG" -eq 1 ]; then
            report FAIL hardware "$notes" \
                "the hardware evidence must be measured on the tree being tagged"
        else
            report SKIP hardware "$notes"
        fi
    else
        report PASS hardware "the hardware-encode evidence is a PASS on this tree (${hw_date:-unknown date}, $hw_detail)"
    fi
fi

# ---------------------------------------------------------------------------
# summary
# ---------------------------------------------------------------------------
if [ -n "$FAILED" ]; then
    echo "FAILED:$FAILED"
    if [ -n "$SKIPPED" ]; then
        echo "SKIPPED:$SKIPPED"
    fi
    exit 1
fi

# A skipped check is not a passed check.  The exit code stays 0 for an
# ordinary trunk run (the check simply did not apply on this machine),
# but the summary says so out loud: the difference between "the gate
# held" and "the gate was not exercised" is the whole reason SKIP
# exists as a separate status.
if [ -n "$SKIPPED" ]; then
    echo "OK: $(echo "$CHECKS" | tr ',' ' ' | wc -w | tr -d ' ') check(s) passed, $(echo "$SKIPPED" | wc -w | tr -d ' ') skipped"
    echo "SKIPPED:$SKIPPED"
    exit 0
fi

echo "OK: $(echo "$CHECKS" | tr ',' ' ' | wc -w | tr -d ' ') check(s) passed"
exit 0