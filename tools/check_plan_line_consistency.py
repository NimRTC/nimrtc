#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""check_plan_line_consistency.py -- the plan documents must agree with
each other, not only with the tree.

`tools/check_v14_plan_status.py` and `tools/check_v14x_plan_status.py`
both answer the same kind of question: *does the tree still look the way
this plan says it looks?*  They are good at that, and they were green
while three plan documents contradicted each other about **which release
line** a work item belongs to and **which number** it carries.

The contradiction was invisible to them because it was not in the tree.
It was between the documents:

  * `v1.4-plan.md` 11.4.1 put the four collaborators at A1..A4 and the
    national-crypto SRTP items at A5..A8, and made A1..A8 **Gate A** for
    the `v1.4.0` tag.
  * The document that used to be `v1.5-plan.md` had put `RtcpProcessor`
    at **A2** and `AudioPipeline` at **A3**, and put the national-crypto
    work at **V1** -- the *same* A numbers meaning *different* things in
    two live documents.
  * `post-v1.4-gap-inventory.md` carried both allocations at once.

And the contradiction was a **deadlock**: Gate A said the tag waits for
A1..A8; the v1.5 plan said it does not start until the tag is published,
and put A1/A2 on its own milestone.  Neither document could move.

This checker exists so that the *second* such contradiction cannot be
created silently.

## The rules

Each rule is a shape that really occurred, or would have:

  1. **collision** -- a cross-reference table must agree with the
     authoritative table about which number belongs to which item.
     `A2` must not mean `AudioPipeline` in one document and
     `RtcpProcessor` in another.
  2. **double ownership** -- exactly one document may *own* an item.
  3. **gate-a** -- the authoritative table must list all eight of
     A1..A8, and no other document may own them.  They are the tag
     *before* work; the `1.4.x` line is the tag *after* work.
  4. **deadlock** -- no item may be placed *before* the `v1.4.0` tag by
     one document and *after* it by another.

Rules 1 and 3 are the owner's 2026-11-29 decision expressed as a
check, so the decision cannot be quietly undone by the next person who
edits a table.

## How the tables are found

A plan document has many tables, and only some of them allocate work
items.  The checker does not guess: an allocation table carries an HTML
comment marker immediately above it:

    <!-- plan-table: gate-a -->
    | A1 | `VideoPipeline` collaborator — ... | ... |

    <!-- plan-table: gap-map -->
    | 5.2.1 `VideoPipeline` | **A1 — `v1.4-plan.md` 11.4.1** | ... |

`gate-a` is the **authoritative** table: it owns the items it lists.
`gap-map` is a **cross-reference**: it points at items another document
owns, and the checker verifies that each pointer is correct.

The markers are comments, so they do not change how the documents read,
and they make the machine's reading of the document *explicit* -- which
is the whole point of a checker that has to survive being wrong.

## The keys

Two documents describe the same item differently in prose, but they
agree on at least one key: the backticked name (`VideoPipeline`) or the
inventory reference (`5.2.1`).  Both are collected, and a cross-reference
row is resolved against the authoritative table by matching **either**.

## Usage

    python tools/check_plan_line_consistency.py             # the report
    python tools/check_plan_line_consistency.py --json
    python tools/check_plan_line_consistency.py --strict     # non-zero on FAIL
    python tools/check_plan_line_consistency.py --self-test

The flags mirror the other two plan checkers, so "run the plan checker"
means the same thing wherever it is run.

## Self-test

The self-test does not use the real documents for its *verdicts*: a
checker that is green because the tree is green is not a checker.  It
builds synthetic corpora with known answers -- a swapped A2/A3, a
dropped row, a before/after pair, a double-owned item -- and requires
the right verdict for each.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

V14_PLAN = ROOT / "docs" / "plan" / "v1.4-plan.md"
V14X_PLAN = ROOT / "docs" / "plan" / "v1.4x-loss-layers-plan.md"
INVENTORY = ROOT / "docs" / "plan" / "post-v1.4-gap-inventory.md"

SOURCES = (
    ("v1.4-plan.md", V14_PLAN),
    ("v1.4x-loss-layers-plan.md", V14X_PLAN),
    ("gap-inventory", INVENTORY),
)

# The Gate A list: the eight supplementary items of `v1.4-plan.md` 11.4.1.
GATE_A = ("A1", "A2", "A3", "A4", "A5", "A6", "A7", "A8")

# The marker that says "the table below allocates work items".
TABLE_MARKER = re.compile(r"<!--\s*plan-table:\s*([a-z-]+)\s*-->")

# An item id: a letter followed by digits (A1, R7, V3).  A digit is
# required so that a word like "ADR" is not an item.
ITEM_ID = re.compile(r"\b([A-Z]\d+)\b")

# A cell that *starts* with an item id, followed by anything: the
# cross-reference tables write "**A1 -- `v1.4-plan.md` 11.4.1**" and the
# authoritative tables write "**A1**" alone.
ITEM_CELL = re.compile(r"^([A-Z]\d+)\b")

# A backticked capitalised identifier -- the name of a class, a member, a
# function: `VideoPipeline`, `SecuritySuite::Sm4Gcm`.
BACKTICKED_NAME = re.compile(r"`([A-Z][A-Za-z0-9_]*(?:::[A-Za-z0-9_]+)?)`")

# An inventory reference: 5.2.1, 6.3.2 -- with or without the section
# sign.  This is the second, prose-independent key for an item.  The
# section number is restricted to 2..9 so that the plans' own section
# references (11.4.1, 8a.2, 5.2.1) do not leak in as item keys.
INVENTORY_REF = re.compile(r"(?:§\s*)?\b([2-9]\.\d+\.\d+)\b")

# The phrases that place work before / after the `v1.4.0` tag.  These
# are the owner's own wordings; they are matched literally rather than
# guessed at.
BEFORE_TAG = ("gate a", "before the `v1.4.0` tag",
              "before** the `v1.4.0` tag")
AFTER_TAG = ("after the `v1.4.0` tag", "after** the `v1.4.0` tag",
             "post-tag", "post tag")


class Finding:
    """One inconsistency, with enough context to act on it."""

    def __init__(self, kind: str, detail: str) -> None:
        self.kind = kind
        self.detail = detail

    def __str__(self) -> str:
        return "%s: %s" % (self.kind, self.detail)


def _cells(row: str) -> list[str]:
    """The cells of a markdown table row, without the pipes."""
    stripped = row.strip()
    if stripped.startswith("|"):
        stripped = stripped[1:]
    if stripped.endswith("|"):
        stripped = stripped[:-1]
    return [c.strip() for c in stripped.split("|")]


def _clean(text: str) -> str:
    """Strip the markdown decoration a table cell carries."""
    return text.replace("**", "").replace("`", "").strip()


def expand_ids(text: str) -> set[str]:
    """Every item id a piece of text mentions, ranges expanded.

    `A5–A8` is four items, not two: the owner decision (and this
    checker's rule 3) counts A5, A6, A7 and A8 separately, so a range
    that spans them must not be under-counted.
    """
    found: set[str] = set(ITEM_ID.findall(text))
    for match in re.finditer(
            r"\b([A-Z])(\d+)\s*[\u2013\u2014-]\s*([A-Z])(\d+)\b", text):
        first, low, last_letter, high = match.groups()
        if first != last_letter:
            continue
        for number in range(int(low), int(high) + 1):
            found.add("%s%d" % (first, number))
    return found


def row_keys(row: str) -> set[str]:
    """The keys a table row is about.

    Two documents describe the same item differently in prose, but they
    agree on at least one key -- the backticked name, or the inventory
    reference.  Both are collected, and a cross-reference row is
    resolved against the authoritative table by matching **either**.
    """
    keys: set[str] = set()
    for match in BACKTICKED_NAME.finditer(row):
        keys.add(match.group(1))
    for match in INVENTORY_REF.finditer(row):
        keys.add(match.group(1))
    return keys


class Table:
    """One marked allocation table."""

    def __init__(self, document: str, role: str, rows: list[str]) -> None:
        self.document = document
        self.role = role
        self.rows = rows
        self.entries: list[tuple[str, set[str]]] = []
        self.problems: list[str] = []
        self._parse()

    def _parse(self) -> None:
        for row in self.rows:
            cells = _cells(row)
            if len(cells) < 2:
                continue

            # Which cell carries the item id?  The tables do not agree
            # on a column: the authoritative table puts the id alone in
            # the first cell, the cross-reference tables put it in a
            # cell with prose around it ("**A1 -- `v1.4-plan.md`
            # 11.4.1**"), and the gap inventory puts it in the last
            # cell.  So the id is found by scanning the cells for one
            # that carries an id, rather than assuming a column.
            item = None
            is_range = False
            for cell in cells:
                found = expand_ids(cell)
                if not found:
                    continue
                if len(found) == 1:
                    item = next(iter(found))
                    break
                # A range ("A5--A8"): the row is about several items.
                is_range = True
                break
            if item is None:
                if is_range:
                    # A range row says several items at once.  It is
                    # not used for the per-item rules (it does not say
                    # which number means what), but it must still be
                    # *readable*, so its keys are checked.
                    keys = row_keys(row)
                    if not keys:
                        self.problems.append(
                            "the range row names nothing the items can be "
                            "recognised by")
                continue

            keys = row_keys(row)
            if not keys:
                self.problems.append(
                    "the row for %s names nothing the item can be "
                    "recognised by" % item)
                continue
            self.entries.append((item, keys))

    def keys_of(self, item: str) -> set[str]:
        """Every key the table uses for one item."""
        keys: set[str] = set()
        for entry_item, entry_keys in self.entries:
            if entry_item == item:
                keys |= entry_keys
        return keys


class Document:
    """What one plan document says about the allocation."""

    def __init__(self, label: str, text: str) -> None:
        self.label = label
        self.text = text
        self.tables: list[Table] = []
        self.before: set[str] = set()   # ids placed before the tag
        self.after: set[str] = set()    # ids placed after the tag
        self.ambiguous = 0
        self._parse()

    def _parse(self) -> None:
        pending: str | None = None
        collecting: list[str] | None = None

        for raw in self.text.split("\n"):
            row = raw.strip()

            low = row.lower()
            before = any(marker in low for marker in BEFORE_TAG)
            after = any(marker in low for marker in AFTER_TAG)
            if before and after:
                # A line that says both is talking about the boundary,
                # not placing an item.  Counting it either way is how a
                # false deadlock gets reported.
                before = after = False
                self.ambiguous += 1

            if before:
                self.before |= expand_ids(row)
            if after:
                self.after |= expand_ids(row)

            marker = TABLE_MARKER.search(row)
            if marker:
                pending = marker.group(1)
                collecting = []
                continue

            if collecting is not None:
                if row.startswith("|") and row.endswith("|"):
                    collecting.append(row)
                    continue
                # The table ended.  A marker with no table under it is a
                # finding, not a skip.
                if pending is not None:
                    if not collecting:
                        self.tables.append(Table(self.label, pending, []))
                        self.tables[-1].problems.append(
                            "the marker says '%s' but no table follows it"
                            % pending)
                    else:
                        self.tables.append(Table(self.label, pending,
                                                 collecting))
                pending = None
                collecting = None

        if collecting is not None and pending is not None:
            if not collecting:
                self.tables.append(Table(self.label, pending, []))
                self.tables[-1].problems.append(
                    "the marker says '%s' but no table follows it" % pending)
            else:
                self.tables.append(Table(self.label, pending, collecting))


def check(documents: list[Document]) -> list[Finding]:
    """The findings for a set of parsed documents."""
    findings: list[Finding] = []

    for document in documents:
        for table in document.tables:
            for problem in table.problems:
                findings.append(Finding("parse", "%s: %s"
                                        % (document.label, problem)))

    # -- the authoritative tables --------------------------------------
    authorities: list[Table] = []
    for document in documents:
        for table in document.tables:
            if table.role == "gate-a":
                authorities.append(table)

    # id -> the keys it is known by, from the authoritative tables.
    known: dict[str, set[str]] = {}
    key_to_id: dict[str, str] = {}
    for table in authorities:
        for item, keys in table.entries:
            known.setdefault(item, set()).update(keys)
            for key in keys:
                key_to_id.setdefault(key, item)

    # -- rule 3: the Gate A list ---------------------------------------
    if authorities:
        missing = [item for item in GATE_A if item not in known]
        if missing:
            findings.append(Finding(
                "gate-a",
                "the authoritative table must list %s -- the Gate A list "
                "is %s" % (", ".join(missing), ", ".join(GATE_A))))

    # -- rule 1: the cross-references must agree -----------------------
    for document in documents:
        for table in document.tables:
            if table.role != "gap-map":
                continue
            for item, keys in table.entries:
                # The row claims an id and names the item by key.  The
                # authoritative table says which id that key belongs to.
                # If they differ, the two documents mean different
                # things by the same number.
                resolved = {key_to_id[key] for key in keys
                            if key in key_to_id}
                if not resolved:
                    # The row names nothing the authoritative table
                    # knows.  Two cases: the row is about an item the
                    # authoritative table does not own (the 1.4.x
                    # plan's own V-items, for instance), or the
                    # authoritative table lost the row.
                    #
                    # The first case is legitimate -- a cross-reference
                    # table may point at items that live elsewhere --
                    # so it is only a finding when the row *claims* an
                    # id that the authoritative table also uses.
                    claimed = [other for other in known
                               if other in GATE_A]
                    if item in claimed:
                        findings.append(Finding(
                            "unresolved",
                            "%s: the row for %s names %s, which no "
                            "authoritative table lists"
                            % (document.label, item,
                               ", ".join(sorted(keys)) or "nothing")))
                    continue
                if item not in resolved:
                    findings.append(Finding(
                        "collision",
                        "%s: the row calls the item %s, but the "
                        "authoritative table gives that number to %s "
                        "(the row names %s)"
                        % (document.label, item,
                           ", ".join(sorted(resolved)),
                           ", ".join(sorted(keys)))))
                    continue

    # -- rule 2: no double ownership -----------------------------------
    owners_of: dict[str, list[str]] = {}
    for document in documents:
        for table in document.tables:
            if table.role != "gate-a":
                continue
            for item, _keys in table.entries:
                label = "%s (%s)" % (document.label, table.role)
                if label not in owners_of.setdefault(item, []):
                    owners_of[item].append(label)
    for item, labels in sorted(owners_of.items()):
        if len(labels) > 1:
            findings.append(Finding(
                "double-ownership",
                "%s is owned by %s" % (item, " and ".join(labels))))

    # -- the 1.4.x line must not own Gate A material -------------------
    for document in documents:
        if document.label != "v1.4x-loss-layers-plan.md":
            continue
        for table in document.tables:
            if table.role != "gate-a":
                continue
            owned = [item for item, _keys in table.entries
                     if item in GATE_A]
            if owned:
                findings.append(Finding(
                    "gate-a",
                    "the 1.4.x line must not own %s -- the Gate A items "
                    "are merged *before* the v1.4.0 tag, and this line is "
                    "what comes after it" % ", ".join(sorted(owned))))

    # -- rule 4: no deadlock -------------------------------------------
    #
    # A deadlock is: an item the tag **waits for** is placed **after** the
    # tag by another document.  The set of "items the tag waits for" is
    # the authoritative table's own list (A1--A8) -- not every id that
    # happens to appear near the phrase "before the tag".
    #
    # Why the restriction matters: the before/after detectors are
    # deliberately phrase-driven, so they pick up incidental ids near a
    # mention of the tag (a dependency like D1, a decision row like B3, a
    # reference like P4).  Comparing those across documents would report
    # a deadlock for an id nobody scheduled -- a false positive that
    # trains the reader to ignore the rule.
    tag_gated = set(known)
    for i, first in enumerate(documents):
        for second in documents[i + 1:]:
            for before, after, before_doc, after_doc in (
                    (first.before, second.after, first, second),
                    (second.before, first.after, second, first)):
                both = (before & after) & tag_gated
                if both:
                    findings.append(Finding(
                        "deadlock",
                        "%s places %s before the v1.4.0 tag and %s places "
                        "the same item after it"
                        % (before_doc.label, ", ".join(sorted(both)),
                           after_doc.label)))

    return findings


def report(documents: list[Document]) -> tuple[list[str], list[Finding]]:
    findings = check(documents)
    lines = []
    for document in documents:
        tables = ", ".join("%s(%d row(s))" % (table.role, len(table.entries))
                           for table in document.tables) or "no marked table"
        lines.append("  %-30s %s" % (document.label, tables))
    if findings:
        lines.append("")
        lines.append("%d inconsistency(ies):" % len(findings))
        for finding in findings:
            lines.append("  FAIL  %s" % finding)
    else:
        lines.append("")
        lines.append("OK -- the plan documents agree with each other.")
    return lines, findings


# --------------------------------------------------------------------------
# The self-test
# --------------------------------------------------------------------------

GOOD_GATE = """<!-- plan-table: gate-a -->
| # | Supplementary item | Inventory ref | Why on 1.4 | Slice |
|---|---|---|---|---|
| A1 | `VideoPipeline` collaborator — move video orchestration | 5.2.1 | the last step of ADR-025 | `v1-video-pipeline-collaborator` |
| A2 | `AudioPipeline` collaborator — audio orchestration | 5.2.2 | its blocker landed | `v1-audio-pipeline-collaborator` |
| A3 | `RtcpProcessor` collaborator — RTCP parse | 5.2.3 | independent | `v1-rtcp-processor-collaborator` |
| A4 | `TransportManager` collaborator — ICE/DTLS orchestration | 5.2.4 | its blocker landed | `v1-transport-manager-collaborator` |
| A5 | `SecuritySuite::Sm4Gcm` enum value | 6.3.1 | additive | `v1-gm-srtp-suite` |
| A6 | SM4-GCM SRTP backend implementation | 6.3.2 | needs A5 first | `v1-gm-srtp-backend` |
| A7 | SM4-GCM SRTP test vectors | 6.3.3 | same PR as A6 | `v1-gm-srtp-backend` |
| A8 | Engine-side national-crypto profile | 6.3.4 | sits next to D6 | `v1-gm-srtp-profile` |
"""

GOOD_MAP = """## 8. The `1.4.x` line

<!-- plan-table: gap-map -->
| Gap inventory item | This plan | Why |
|---|---|---|
| 5.2.1 `VideoPipeline` | **A1 — `v1.4-plan.md` 11.4.1** | Gate A |
| 5.2.2 `AudioPipeline` | **A2 — `v1.4-plan.md` 11.4.1** | idem |
| 5.2.3 `RtcpProcessor` | **A3 — `v1.4-plan.md` 11.4.1** | idem |
| 5.2.4 `TransportManager` | **A4 — `v1.4-plan.md` 11.4.1** | idem |
"""

# The same ids, but A2 and A3 swapped -- exactly the 2026-11-29 defect.
COLLIDING_MAP = """## 8. The `1.4.x` line

<!-- plan-table: gap-map -->
| Gap inventory item | This plan | Why |
|---|---|---|
| 5.2.1 `VideoPipeline` | **A1 — `v1.4-plan.md` 11.4.1** | Gate A |
| 5.2.3 `RtcpProcessor` | **A2 — `v1.4-plan.md` 11.4.1** | idem |
| 5.2.2 `AudioPipeline` | **A3 — `v1.4-plan.md` 11.4.1** | idem |
| 5.2.4 `TransportManager` | **A4 — `v1.4-plan.md` 11.4.1** | idem |
"""

# A row that lost its content: the "cannot parse" path.
MISSING_ROW = """<!-- plan-table: gate-a -->
| # | Supplementary item | Why on 1.4 | Slice |
|---|---|---|---|
| A1 | `VideoPipeline` collaborator — move video orchestration | the last step | `v1-video-pipeline-collaborator` |
| A2 |  |  |  |
"""

# The deadlock: one document before the tag, the other after it.
BEFORE = GOOD_GATE + """
Gate A is cleared when **A1–A8 are signed and merged**.
"""

AFTER = """## 8. The `1.4.x` line

<!-- plan-table: gap-map -->
| Gap inventory item | This plan | Why |
|---|---|---|
| 5.2.1 `VideoPipeline` | **A1** | after the `v1.4.0` tag |
| 5.2.2 `AudioPipeline` | **A2** | after the `v1.4.0` tag |
"""


def self_test() -> int:
    """Prove the checker can say FAIL, and that it is not vacuous."""
    failures: list[str] = []

    def check_(condition: bool, message: str) -> None:
        if not condition:
            failures.append(message)

    def kinds(texts: list[tuple[str, str]]) -> set[str]:
        documents = [Document(label, text) for label, text in texts]
        return {finding.kind for finding in check(documents)}

    # -- the agreeing corpus must be clean -----------------------------
    got = kinds([("v1.4-plan.md", GOOD_GATE),
                 ("v1.4x-loss-layers-plan.md", GOOD_MAP)])
    check_(got == set(),
           "two agreeing documents must produce no findings, but got %s"
           % sorted(got))

    # -- the number collision must be caught ---------------------------
    got = kinds([("v1.4-plan.md", GOOD_GATE),
                 ("v1.4x-loss-layers-plan.md", COLLIDING_MAP)])
    check_("collision" in got,
           "a swapped A2/A3 must be reported as a collision, but got %s"
           % sorted(got))

    # -- a row that lost its content must be caught --------------------
    got = kinds([("v1.4-plan.md", MISSING_ROW)])
    check_("parse" in got,
           "a row that names nothing must be reported, but got %s"
           % sorted(got))

    # -- the deadlock shape must be caught ------------------------------
    got = kinds([("v1.4-plan.md", BEFORE),
                 ("v1.4x-loss-layers-plan.md", AFTER)])
    check_("deadlock" in got,
           "an item that is before the tag in one document and after it "
           "in another must be reported, but got %s" % sorted(got))

    # -- and the deadlock check must not fire on the agreeing corpus ---
    got = kinds([("v1.4-plan.md", GOOD_GATE),
                 ("v1.4x-loss-layers-plan.md", GOOD_MAP)])
    check_("deadlock" not in got,
           "the agreeing corpus must not be reported as a deadlock")

    # -- the before/after detectors must actually see the phrases ------
    before = Document("a", BEFORE)
    after = Document("b", AFTER)
    check_({"A1", "A2", "A3", "A4"} <= before.before,
           "the before-the-tag detector must find A1..A4 in the synthetic "
           "corpus, found %s" % sorted(before.before))
    check_({"A5", "A6", "A7", "A8"} <= before.before,
           "a range like A1–A8 must expand to every id it spans, found %s"
           % sorted(before.before))
    check_({"A1", "A2"} <= after.after,
           "the after-the-tag detector must find A1, A2 in the synthetic "
           "corpus, found %s" % sorted(after.after))

    # -- the parser must find the ids it is supposed to find -----------
    document = Document("a", GOOD_GATE)
    check_([problem for table in document.tables
            for problem in table.problems] == [],
           "the agreeing corpus must parse cleanly: %s"
           % [problem for table in document.tables
              for problem in table.problems])
    check_(len(document.tables) == 1,
           "the marker must select exactly one table, found %d"
           % len(document.tables))
    table = document.tables[0]
    check_(table.role == "gate-a",
           "the table's role must be gate-a, got %r" % table.role)
    check_("VideoPipeline" in table.keys_of("A1"),
           "A1 must be keyed by VideoPipeline, got %s"
           % sorted(table.keys_of("A1")))
    check_("5.2.1" in table.keys_of("A1"),
           "A1 must be keyed by its inventory reference too, got %s"
           % sorted(table.keys_of("A1")))

    # -- rule 3: a missing Gate A item must be reported ----------------
    partial = GOOD_GATE.replace(
        "| A8 | Engine-side national-crypto profile | 6.3.4 | sits next "
        "to D6 | `v1-gm-srtp-profile` |\n", "")
    got = kinds([("v1.4-plan.md", partial)])
    check_("gate-a" in got,
           "a Gate A list that lost A8 must be reported, but got %s"
           % sorted(got))

    # -- the 1.4.x line must not own Gate A material -------------------
    got = kinds([("v1.4-plan.md", GOOD_GATE),
                 ("v1.4x-loss-layers-plan.md", GOOD_GATE)])
    check_("gate-a" in got or "double-ownership" in got,
           "a Gate A item owned by both documents must be reported, but "
           "got %s" % sorted(got))

    # -- rule 4 is restricted to the tag-gated items -------------------
    #
    # The before/after detectors are phrase-driven, so they pick up
    # incidental ids near a mention of the tag.  Only the items the tag
    # actually waits for can deadlock the release, so only those count.
    #
    # The corpus: one document says "D1 landed before the tag" and the
    # other says "D1 is after the tag".  D1 is not a Gate A item, so
    # that is not a deadlock -- and reporting it would train the reader
    # to ignore the rule.
    incidental = kinds([
        ("v1.4-plan.md", GOOD_GATE + "\nD1 landed before the `v1.4.0` tag.\n"),
        ("v1.4x-loss-layers-plan.md",
         "D1 is after the `v1.4.0` tag.\n"),
    ])
    check_("deadlock" not in incidental,
           "an id that is not a Gate A item must not produce a deadlock "
           "finding, but got %s" % sorted(incidental))

    # -- and the restriction must not hide a real deadlock -------------
    real = kinds([("v1.4-plan.md", BEFORE),
                  ("v1.4x-loss-layers-plan.md", AFTER)])
    check_("deadlock" in real,
           "the restriction must not hide a real Gate A deadlock, but got %s"
           % sorted(real))

    if failures:
        print("FAIL -- the self-test caught a misclassification:")
        for failure in failures:
            print("  - %s" % failure)
        return 1
    print("PASS -- the self-test confirms every classification.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true",
                        help="check the checker")
    parser.add_argument("--json", action="store_true",
                        help="machine-readable output")
    parser.add_argument("--strict", action="store_true",
                        help="exit non-zero on any finding")
    args = parser.parse_args()

    if args.self_test:
        return self_test()

    documents = []
    for label, path in SOURCES:
        if path.exists():
            documents.append(Document(label, path.read_text(encoding="utf-8")))

    if not documents:
        print("FAIL -- none of the plan documents were found.")
        return 1

    lines, findings = report(documents)

    if args.json:
        print(json.dumps({
            "documents": [document.label for document in documents],
            "tables": {document.label: [table.role for table in document.tables]
                       for document in documents},
            "findings": [{"kind": finding.kind, "detail": finding.detail}
                         for finding in findings],
        }, indent=2))
    else:
        print("plan line consistency -- %d document(s) compared"
              % len(documents))
        for line in lines:
            print(line)

    if findings and args.strict:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
