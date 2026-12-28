"""Verify or fast-forward a vendored Clot subtree. Run this file in the host repo."""
import argparse
from pathlib import Path
import re
import subprocess
import sys


def git(root, *args):
    return subprocess.check_output(["git", "-C", str(root), *args], text=True, encoding="utf-8").strip()


def check(root, prefix, required):
    # The squash commit's tree is the upstream engine alone. A --rejoin merge
    # also mentions the prefix but contains the full host tree.
    pin = git(root, "log", "--no-merges", "-1", "--format=%T",
              "--grep=^git-subtree-dir: " + re.escape(prefix) + "$", "HEAD")
    if not pin:
        if not required and git(root, "rev-parse", "--is-shallow-repository") == "true":
            print("Clot version check skipped: subtree history unavailable in a shallow clone.")
            return
        raise SystemExit("Missing Clot subtree history for " + prefix)
    dirty = git(root, "status", "--porcelain", "--untracked-files=all", "--", prefix)
    if dirty or git(root, "rev-parse", "HEAD:" + prefix) != pin:
        raise SystemExit(f"{prefix} differs from its imported Clot tree. Change clot-win/engine upstream.")
    print(f"{prefix} matches Clot tree {pin[:12]}")
    return pin


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--update", type=Path, metavar="CLOT_WIN", help="local Clot repository")
    ap.add_argument("--ref", default="main", help="committed branch, release tag or SHA")
    args = ap.parse_args()
    folder = Path(__file__).resolve().parent
    root = next((p for p in folder.parents if (p / ".git").exists()), None)
    if root is None and not args.update:
        print("Clot version check skipped: source archive without Git metadata.")
        return
    if not root or folder.name != "clot" or folder.parent.name != "vendor":
        ap.error("run the copy inside the host's vendor/clot folder")
    prefix = folder.relative_to(root).as_posix()
    current = check(root, prefix, bool(args.update))
    if not args.update:
        return
    if git(root, "status", "--porcelain"):
        ap.error("commit local changes in the host before updating")
    source = args.update.resolve(strict=True)
    revision = git(source, "rev-parse", "--verify", "--end-of-options", args.ref + "^{commit}")
    tree = git(source, "rev-parse", revision + ":engine")
    if tree == current:
        print("Already current.")
        return
    split = git(source, "subtree", "split", "--prefix=engine", revision)
    git(root, "fetch", "--no-tags", str(source), split)
    if git(root, "rev-parse", split + "^{tree}") != tree:
        raise SystemExit("Clot subtree does not match requested revision")
    git(root, "subtree", "merge", "--squash", "--prefix=" + prefix,
        "-m", "Sync Clot recording engine from " + revision[:12], split)
    if check(root, prefix, True) != tree:
        raise SystemExit("Unexpected Clot tree after update")


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as error:
        sys.exit(error.returncode)
