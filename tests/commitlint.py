#!/usr/bin/env python3
"""Hold commit messages to the form AGENTS.md states under "Commits".

    commitlint.py FILE   one message, as git hands it to the commit-msg hook
    commitlint.py        each commit from the one that added this file, merges and bots aside

What it reads is the form: the subject, the widths, the footers. Whether the evidence in a body
is true, or enough, is for the author and the reader. anchor.sh owns the `Bench:` line.

Exit codes:  0 every message keeps the form   1 findings   2 git gave nothing to read
"""

import argparse
import re
import subprocess
import sys
from collections.abc import Iterator
from pathlib import Path

SUBJECT_WIDTH = 72
BODY_WIDTH = 80
TYPES = "build ci docs feat fix perf refactor sync test"

SUBJECT = re.compile(rf"({TYPES.replace(' ', '|')})(?:\([^()\s][^()]*\))?!?: (\S.*)")
UPSTREAM_SHA = re.compile(r" \([0-9a-f]{7,40}\)$")

# A footer names an author and nobody else, so of the `<word>-by:` ones only the co-author's
# stays, and that one for a person. A tool signs with a robot's name or an address no person
# writes from; GitHub's private address for a person has digits and a name before the `@`.
CREDIT = re.compile(r"\s*[\w-]+-by\s*:|\W*generated (?:by|with) \[", re.I)
COAUTHOR = re.compile(r"\s*co-authored-by\s*:", re.I)
TOOL = re.compile(r"\[bot\]|<(?:no-?reply|cursoragent|\d+\+copilot)@", re.I)

# The commits git folds into another one, which no pushed branch keeps.
FOLDED = ("fixup! ", "squash! ", "amend! ")
SCISSORS = re.compile(r"^# -+ >8 -+$", re.M)


def subject_problems(subject: str) -> Iterator[str]:
    """Name each way SUBJECT leaves the form."""
    if len(subject) > SUBJECT_WIDTH:
        yield f"the subject has {len(subject)} characters, past {SUBJECT_WIDTH}"
    parts = SUBJECT.fullmatch(subject)
    if not parts:
        yield f"the subject is not `type(scope): description`, with a type of: {TYPES}"
        return
    kind, description = parts.groups()
    if description[0].isupper():
        yield "the description starts with a capital"
    if description.endswith("."):
        yield "the subject ends with a full stop"
    if kind == "sync" and not UPSTREAM_SHA.search(description):
        yield "a sync names no upstream commit: it ends with `(<sha>)`"


def too_wide(line: str) -> bool:
    """Tell a line past the width from one that only holds a word no wrapping can shorten."""
    indent = len(line) - len(line.lstrip())
    word = max(map(len, line.split()), default=0)
    return len(line) > BODY_WIDTH and indent + word <= BODY_WIDTH


def body_problems(body: list[str]) -> Iterator[str]:
    """Name each way BODY, the lines under the subject, leaves the form."""
    if not body:
        yield "there is no body, so nothing carries the evidence"
    elif body[0].strip():
        yield "no blank line parts the subject from the body"
    for number, line in enumerate(body, start=2):
        if too_wide(line):
            yield f"line {number} has {len(line)} characters, past {BODY_WIDTH}"
        if CREDIT.match(line) and not (COAUTHOR.match(line) and not TOOL.search(line)):
            yield f"line {number} is a footer naming a non-author: {line.strip()}"


def problems(message: str) -> list[str]:
    """Name each way MESSAGE leaves the form."""
    subject, *body = message.rstrip().split("\n")
    return [*subject_problems(subject), *body_problems(body)]


def git(*args: str) -> str:
    """Run git in this repository and return what it prints."""
    here = Path(__file__).resolve().parent
    done = subprocess.run(
        ["git", "-C", here, *args], check=True, stdout=subprocess.PIPE, encoding="utf-8"
    )
    return done.stdout


def edited(text: str) -> str:
    """Return the message in an editor's TEXT: no comment, and nothing past the scissors."""
    kept = SCISSORS.split(text, maxsplit=1)[0]
    return "\n".join(line for line in kept.split("\n") if not line.startswith("#"))


def commits_held() -> list[tuple[str, str]]:
    """Return a name and a message for each commit to read, the oldest first.

    The rule holds from the commit that added this file, found by asking git: this branch is
    amended and pushed again, which leaves a SHA written down naming nothing. In a shallow
    clone the oldest commit adds every file, so the run reads all that such a clone holds.
    """
    name = Path(__file__).name
    first = git("log", "-1", "--diff-filter=A", "--format=%H", "--", name).strip()
    if not first:
        return []
    revisions = ["HEAD", "--not", f"{first}^@", "--"]
    log = git("log", "-z", "--reverse", "--no-merges", "--format=%h%n%an%n%B", *revisions)
    found = []
    for record in filter(None, log.split("\0")):
        name, author, message = record.split("\n", 2)
        if not author.endswith("[bot]"):
            found.append((name, message))
    return found


def main() -> int:
    """Read the messages asked for and print what is wrong with each."""
    parser = argparse.ArgumentParser(description=(__doc__ or "").split("\n")[0])
    parser.add_argument("file", nargs="?", type=Path, help="a message in a file")
    file = parser.parse_args().file

    if file:
        message = edited(file.read_text(encoding="utf-8"))
        read = [] if message.startswith(FOLDED) else [("this message", message)]
    else:
        try:
            read = commits_held()
        except subprocess.CalledProcessError as refusal:
            print(f"commitlint: {refusal}")
            return 2
        if not read:
            print("commitlint: SKIPPED -- no commit adds this file, so there is none to read")
            return 2

    wrong = 0
    for name, message in read:
        if found := problems(message):
            wrong += 1
            print(f"{name}: {message.splitlines()[0] if message.strip() else '(empty)'}")
            print(*(f"  {problem}" for problem in found), sep="\n")
    print(f"commitlint: {len(read)} message(s) read, {wrong} off the form")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
