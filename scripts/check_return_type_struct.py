#!/usr/bin/env python3
"""Scan public headers for the "nested struct defined in the return type"
pattern, which GCC and Clang both reject outright:

    struct Foo { ... } name() const noexcept;   // error: new types may not
                                                // be defined in a return type

The struct must be declared first and then named as the return type:

    struct Foo { ... };
    Foo name() const noexcept;

Why a scanner and not a regular expression
------------------------------------------
The first version of this tool matched the pattern with a regular
expression:

    ^\\s*\\}\\s*([A-Za-z_][A-Za-z0-9_]*)\\s*\\(

and it reported three false positives on the very first run, all of
them the same shape:

        }
        install_backend_callbacks();

`^` with `re.MULTILINE` anchors to a *line*, but `\\s*` matches the
newline too, so "a closing brace, then an identifier, then an open
paren" was matched across a line boundary as readily as within one
line.  A `}` that ends an ordinary inner block, followed on the next
line by a function call, is not a type definition in a return type --
it is just code.  The tool reported it anyway, which is how a check
that has never run in CI can sit there for a year with a bug in it
and nobody notices: nothing had ever compared its verdict against the
tree.

So the scan is now a real one.  It walks the text, tracks brace depth,
and looks at what follows a `}` that *closes a class or struct body*:
if an identifier and then `(` follow it, the identifier is being used
as a return type, and the type was defined in the return type -- which
is the construct the compiler rejects.

A `--self-test` mode pins the machinery with fixtures, including the
exact shape that produced the false positives.  A check whose verdict
is never compared against a fixture is a check whose verdict nobody
can trust.

Usage
-----
    python scripts/check_return_type_struct.py
    python scripts/check_return_type_struct.py --self-test
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"

# A type name immediately followed by '(' -- the shape that says "this
# identifier is being used as a function's return type".  The leading
# `\s*` matters: the closing brace and the name that follows it are
# often on different lines.
CALL_SHAPE = re.compile(r"\s*([A-Za-z_][A-Za-z0-9_]*)\s*\(")

# Names that can never be a return type: control-flow keywords and the
# log macros.
NEVER_A_TYPE = {
    "if", "while", "for", "switch", "catch", "return", "do", "else",
    "NIMRTC_LOG_INFO", "NIMRTC_LOG_WARN", "NIMRTC_LOG_ERROR",
    "NIMRTC_LOG_DEBUG", "NIMRTC_LOG_TRACE",
}

# The keywords that open a class or struct body.  Only a `}` that
# closes one of these can close a *type* body.
TYPE_OPENERS = ("class", "struct", "union", "enum")

SKIP = {"third_party", "build"}

# The text that is not code: comments and string and character
# literals.  A brace inside a comment must not count toward depth, and
# a `}` inside a string literal must not look like the end of a type
# body.
BLOCK_COMMENT = re.compile(r"/\*.*?\*/", re.DOTALL)
LINE_COMMENT = re.compile(r"//[^\n]*")
STRING_LITERAL = re.compile(r'"(?:\\.|[^"\\])*"', re.DOTALL)
CHAR_LITERAL = re.compile(r"'(?:\\.|[^'\\])*'")


def blank_non_code(text: str) -> str:
    """Replace comments and literals with spaces, keeping the offsets.

    The offsets have to survive, because the report points at a line
    in the original file.
    """
    def blank(match):
        return "".join(ch if ch == "\n" else " " for ch in match.group(0))

    text = BLOCK_COMMENT.sub(blank, text)
    text = STRING_LITERAL.sub(blank, text)
    text = CHAR_LITERAL.sub(blank, text)
    text = LINE_COMMENT.sub(blank, text)
    return text


def strip_strings(text: str) -> str:
    """Blank out string and character literals only.

    Comments are kept here: a `}` inside a comment does not close a
    type body either, but the caller strips comments separately so
    that the two can be reasoned about independently.
    """
    def blank(match):
        return "".join(ch if ch == "\n" else " " for ch in match.group(0))

    text = STRING_LITERAL.sub(blank, text)
    text = CHAR_LITERAL.sub(blank, text)
    return text


def find_type_body_closures(text: str):
    """Every offset at which a class/struct/union/enum body closes.

    The scanner tracks brace depth.  A `}` closes a *type* body when
    the body it closes was opened by one of the type keywords -- that
    is, when the enclosing declaration is a type rather than a
    function body, a namespace, or an ordinary block.

    Returns a list of (offset, name) pairs, where `name` is the
    declared name of the type if it has one.
    """
    # What each open brace belongs to.  `None` means "not a type body".
    stack = []
    # The type keyword that opened the current body, if any.
    pending_type = None
    pending_name = None

    hits = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]

        if ch == "{":
            # Look back for the keyword that introduced this body.
            # The declaration sits between the last `;`, `}`, `{` or
            # `:` and this brace.
            head = text[:i]
            # Take the declaration head: everything after the last
            # statement terminator.
            cut = max(head.rfind(";"), head.rfind("}"), head.rfind("{"))
            decl = head[cut + 1:]
            # The last identifier before the brace.
            words = re.findall(r"[A-Za-z_][A-Za-z0-9_]*", decl)
            is_type = False
            type_name = None
            for idx, word in enumerate(words):
                if word in TYPE_OPENERS:
                    is_type = True
                    if idx + 1 < len(words):
                        type_name = words[idx + 1]
                    break
            stack.append(is_type)
            if is_type:
                pending_type = type_name
                pending_name = type_name
            i += 1
            continue

        if ch == "}":
            was_type = stack.pop() if stack else False
            if was_type:
                hits.append((i, pending_name))
                pending_name = None
            i += 1
            continue

        i += 1

    return hits


def scan(text: str):
    """Every (offset, name) at which a type body closes into a call.

    The construct the compiler rejects is a type body that is *closed*
    and then immediately used as a return type:

        struct Foo { ... } name() const noexcept;

    So after a type body's closing brace, an identifier followed by
    `(` is the signal.  The identifier must also not be a keyword
    that can never be a type.
    """
    text = blank_non_code(text)
    hits = []

    for offset, type_name in find_type_body_closures(text):
        rest = text[offset + 1:]
        match = CALL_SHAPE.match(rest)
        if not match:
            continue
        name = match.group(1)
        if name in NEVER_A_TYPE:
            continue
        # A trailing `;` or `,` or `=` right after the brace means the
        # type is being *declared*, not used as a return type -- e.g.
        # `struct Foo { ... } instance;`.  A return type is followed by
        # the function name, and the function name is followed by `(`.
        # The `(` is what distinguishes the two, and the CALL_SHAPE
        # match already required it.  What remains is the case where
        # the identifier after the brace is a *declarator* rather than
        # a function: `struct Foo { ... } instance = ...;` -- there is
        # no `(` there, so it does not match at all.
        hits.append((offset, name, type_name))

    return hits


def self_test() -> int:
    """Pin the scanner with fixtures, including the false-positive shape."""
    failures = []

    # 1. The construct the tool exists for is found.
    bad = """
namespace ns {
struct Foo {
    int x;
} bar() const noexcept;
}
"""
    hits = scan(bad)
    if len(hits) != 1 or hits[0][1] != "bar":
        failures.append("a nested type in a return type was not found: %r"
                        % (hits,))
    else:
        print("[OK  ] a nested type in a return type is found")

    # 2. The shape that produced the false positives is NOT found.
    #    This is verbatim the code in engine_datachannel_state.hpp:
    #    a closing brace that ends an ordinary block, then a call.
    fp = """
class Proxy final : public Base {
public:
    void set_on_message(cb) override {
        {
            std::lock_guard<std::mutex> lock(m);
            cb_ = std::move(cb);
        }
        install_backend_callbacks();
    }
};
"""
    hits = scan(fp)
    if hits:
        failures.append("the ordinary-block shape was reported: %r" % (hits,))
    else:
        print("[OK  ] a closing brace followed by a call is not reported")

    # 3. A plain block, a namespace, and a function body are all
    #    "not a type body".
    plain = """
void f() {
    {
        int x = 1;
    }
    do_thing();
}
"""
    hits = scan(plain)
    if hits:
        failures.append("a function body's brace was reported: %r" % (hits,))
    else:
        print("[OK  ] a function body's brace is not reported")

    # 4. A type declared and then used as a return type on its own
    #    line is legal and must not be reported.
    legal = """
struct Foo {
    int x;
};
Foo name() const noexcept;
"""
    hits = scan(legal)
    if hits:
        failures.append("a legal declaration was reported: %r" % (hits,))
    else:
        print("[OK  ] a legal declare-then-name sequence is not reported")

    # 5. A type body closed into a *variable* declarator is legal.
    legal2 = """
struct Foo {
    int x;
} instance;
"""
    hits = scan(legal2)
    if hits:
        failures.append("a type with a variable declarator was reported: %r"
                        % (hits,))
    else:
        print("[OK  ] a type with a variable declarator is not reported")

    # 6. A brace inside a comment must not close a type body.
    commented = """
struct Foo {
    int x;
    // } bar() const noexcept;
};
"""
    hits = scan(commented)
    if hits:
        failures.append("a commented-out declaration was reported: %r"
                        % (hits,))
    else:
        print("[OK  ] a commented-out declaration is not reported")

    # 7. A brace inside a string literal must not close a type body.
    in_string = """
struct Foo {
    int x;
    const char* s = "} quux() const noexcept;";
};
"""
    hits = scan(in_string)
    if hits:
        failures.append("a string literal was reported: %r" % (hits,))
    else:
        print("[OK  ] a string literal is not reported")

    if failures:
        print("check_return_type_struct self-test FAILED:")
        for line in failures:
            print("  - %s" % line)
        return 1

    print("check_return_type_struct self-test passed.")
    return 0


def main() -> int:
    if "--self-test" in sys.argv[1:]:
        return self_test()

    hits = []
    for path in sorted(SRC.rglob("*.hpp")):
        rel = path.relative_to(ROOT)
        if any(part in SKIP for part in rel.parts):
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for offset, name, type_name in scan(text):
            line_no = text.count("\n", 0, offset) + 1
            hits.append((str(rel), line_no, name, type_name))

    if not hits:
        print("OK: no 'new type in return type' declarations found")
        return 0

    print(f"FOUND {len(hits)} suspect declaration(s):")
    for rel, line_no, name, type_name in hits:
        print(f"  {rel}:{line_no}: {name}() "
              f"(return type defines {type_name} in place)")
    return 1


if __name__ == "__main__":
    sys.exit(main())
