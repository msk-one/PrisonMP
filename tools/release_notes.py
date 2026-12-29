#!/usr/bin/env python3
"""Release notes that Discord shows in full.

The notes of a release (docs/releases/vX.Y.Z.md) are the text of its GitHub
release and of the card posted to Discord. Discord shows at most 4096
characters of a card's text and no tables or pictures, so the notes stay
under that and the standing parts (install, join, host, known limits) live
in docs/install.md.

  release_notes.py check FILE              fails when FILE would not fit
  release_notes.py discord VERSION FILE    posts the card to the webhook in
                                           DISCORD_RELEASE_WEBHOOK (the plain
                                           webhook address, without /github);
                                           does nothing when it is not set
  release_notes.py discord --dry-run VERSION FILE   prints the card instead
"""
import json
import os
import re
import sys
import urllib.error
import urllib.request

LIMIT = 4096
REPOSITORY = "msk-one/PrisonMP"
COLOR = 0xFF7A1A


def card_text(notes):
    """The notes as a Discord card shows them: headings as bold lines."""
    text = notes.replace("\r\n", "\n").strip()
    text = re.sub(r"^#{1,6} +(.+?) *$", r"**\1**", text, flags=re.M)
    return re.sub(r"\n{3,}", "\n\n", text)


def problems(notes):
    found = []
    text = card_text(notes)
    if len(text) > LIMIT:
        found.append("%d characters, Discord shows %d: shorten the notes by %d" % (len(text), LIMIT, len(text) - LIMIT))
    for number, line in enumerate(notes.replace("\r\n", "\n").split("\n"), 1):
        if line.lstrip().startswith("|"):
            found.append("line %d is a table row, Discord does not draw tables" % number)
        if re.search(r"!\[[^\]]*\]\(|<img\b", line):
            found.append("line %d has a picture, Discord does not show it in a card" % number)
    return found


def card(version, notes):
    return {
        "allowed_mentions": {"parse": []},
        "embeds": [{
            "title": "PrisonMP %s" % version.lstrip("v"),
            "url": "https://github.com/%s/releases/tag/%s" % (REPOSITORY, version),
            "description": card_text(notes)[:LIMIT],
            "color": COLOR,
        }],
    }


def main(arguments):
    if len(arguments) == 2 and arguments[0] == "check":
        notes = open(arguments[1], encoding="utf-8").read()
        found = problems(notes)
        for problem in found:
            print("%s: %s" % (arguments[1], problem))
        if found:
            return 1
        print("%s: %d of %d characters" % (arguments[1], len(card_text(notes)), LIMIT))
        return 0
    if arguments and arguments[0] == "discord":
        rest = [a for a in arguments[1:] if a != "--dry-run"]
        dry = len(rest) != len(arguments) - 1
        if len(rest) != 2:
            print(__doc__)
            return 2
        payload = card(rest[0], open(rest[1], encoding="utf-8").read())
        if dry:
            print(json.dumps(payload, indent=2))
            return 0
        address = os.environ.get("DISCORD_RELEASE_WEBHOOK", "").strip()
        if not address:
            print("DISCORD_RELEASE_WEBHOOK is not set: nothing posted")
            return 0
        request = urllib.request.Request(
            address, data=json.dumps(payload).encode("utf-8"), method="POST",
            headers={"Content-Type": "application/json", "User-Agent": "PrisonMP-release (https://github.com/%s)" % REPOSITORY})
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                print("posted to Discord: HTTP %d" % response.status)
        except urllib.error.HTTPError as error:
            # The release is out already: say so and let the build stay green.
            print("::warning::Discord did not take the release card: HTTP %d %s" % (error.code, error.read(300).decode("utf-8", "replace")))
        except (urllib.error.URLError, OSError) as error:
            print("::warning::Discord could not be reached: %s" % type(error).__name__)
        return 0
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
