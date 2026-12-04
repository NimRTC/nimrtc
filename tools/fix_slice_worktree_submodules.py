"""Populate a zelto slice worktree's openh264 submodule from the local module repo.

The slice worktree's submodule clone fails because the promisor remote cannot
serve the missing object over this host's network.  The main repo already has
the module checked out at `.git/modules/src/third_party/openh264/src`, so the
worktree can be given the same content without touching the network:

  1. copy the module repo under the worktree's own gitdir
     (`<repo>/.git/worktrees/<slice>/modules/...`), because a worktree's
     `.git` is a *file*, so the submodule's relative `gitdir:` pointer
     (`../../../../.git/modules/...`) resolves to the wrong place;
  2. write an absolute `gitdir:` pointer in the submodule checkout;
  3. copy the working tree files (they are not in the module repo).

Usage: python tools/fix_slice_worktree_submodules.py <worktree-dir> [<name> ...]
"""

from __future__ import annotations

import os
import shutil
import sys

DEFAULT_MODULES = ("openh264",)


def populate(repo_root: str, worktree: str, module: str) -> bool:
    src_repo = os.path.join(repo_root, ".git", "modules", "src", "third_party", module, "src")
    wt_gitdir = os.path.join(
        repo_root, ".git", "worktrees", os.path.basename(worktree.rstrip("/\\")), "modules",
        "src", "third_party", module, "src",
    )
    wt_sub = os.path.join(worktree, "src", "third_party", module, "src")

    if not os.path.isdir(src_repo):
        print(f"  skip {module}: no local module repo at {src_repo}")
        return False
    if os.path.isdir(wt_repo := wt_gitdir):
        shutil.rmtree(wt_repo)
    os.makedirs(os.path.dirname(wt_gitdir), exist_ok=True)
    shutil.copytree(src_repo, wt_gitdir)

    # working tree content
    src_tree = os.path.join(repo_root, "src", "third_party", module, "src")
    if os.path.isdir(src_tree):
        for item in os.listdir(src_tree):
            if item == ".git":
                continue
            s = os.path.join(src_tree, item)
            d = os.path.join(wt_sub, item)
            if os.path.isdir(s):
                if not os.path.exists(d):
                    shutil.copytree(s, d)
            elif not os.path.exists(d):
                shutil.copy2(s, d)

    os.makedirs(wt_sub, exist_ok=True)
    with open(os.path.join(wt_sub, ".git"), "w", encoding="utf-8", newline="") as fh:
        fh.write(f"gitdir: {wt_gitdir}\n")
    print(f"  fixed {module} -> {wt_gitdir}")
    return True


def main(argv: list[str]) -> int:
    if len(argv) < 2:
        print(__doc__)
        return 2
    repo_root = os.path.abspath(argv[1])
    worktree = os.path.abspath(argv[2])
    modules = argv[3:] or list(DEFAULT_MODULES)
    for module in modules:
        populate(repo_root, worktree, module)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
