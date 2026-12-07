#!/usr/bin/env python3
"""Fills the Mystery Gift delivery cache that runtime/ov_gift.c serves (ZA_MYSTERY_GIFT=1).

  za_gifts.py PROFILE --from-dir DIR      take every *.wa9 (0x2C8 bytes) of DIR
  za_gifts.py PROFILE --download          fetch Project Pokemon's EventsGallery list (needs network; cards are cached in
                                          PROFILE/mystery_gift/cache, so a later run works offline)
  za_gifts.py PROFILE --list              show the card files in PROFILE/mystery_gift/bcat/normal

PROFILE is the profile folder the game runs with (e.g. build/prof-gifts). Cards land in
PROFILE/mystery_gift/bcat/normal/card_<id>, one card per file (a file may also hold several cards back to back: put
such files there by hand). The idea (folder of 0x2C8-byte cards under bcat "normal", card id in bytes 8..9, one file per
card) is Hexveil404/PokeZ-ARecomp's (MIT). No game data is part of this repository; the cards are fetched or supplied
by the user.
"""
import argparse
import json
import os
import sys
import urllib.parse
import urllib.request

CARD = 0x2C8
GALLERY = "https://api.github.com/repos/projectpokemon/EventsGallery/contents/Released/Gen%209/ZA/Wondercards"


def card_id(b):
    return b[8] | b[9] << 8


def put(bcat, b):
    cid = card_id(b)
    os.makedirs(bcat, exist_ok=True)
    with open(os.path.join(bcat, "card_%d" % cid), "wb") as f:
        f.write(b)
    return cid


def http(url, raw):
    req = urllib.request.Request(url, headers={
        "User-Agent": "za-gifts",
        "Accept": "application/vnd.github.raw" if raw else "application/vnd.github+json"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return r.read()


def main():
    for st in (sys.stdout, sys.stderr):   # gallery names carry accents; the console may not be UTF-8
        st.reconfigure(errors="replace")
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("profile")
    ap.add_argument("--from-dir")
    ap.add_argument("--download", action="store_true")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    base = os.path.join(a.profile, "mystery_gift")
    bcat = os.path.join(base, "bcat", "normal")
    if a.list:
        for n in sorted(os.listdir(bcat)) if os.path.isdir(bcat) else []:
            print(n, os.path.getsize(os.path.join(bcat, n)))
        return
    n = 0
    if a.from_dir:
        for name in sorted(os.listdir(a.from_dir)):
            if not name.lower().endswith(".wa9"):
                continue
            b = open(os.path.join(a.from_dir, name), "rb").read()
            if len(b) != CARD:
                print("skip %s: %d bytes, not %d" % (name, len(b), CARD))
                continue
            print("card %d <- %s" % (put(bcat, b), name))
            n += 1
    if a.download:
        cache = os.path.join(base, "cache")
        os.makedirs(cache, exist_ok=True)
        lst = os.path.join(cache, "gallery.json")
        try:
            data = http(GALLERY, False)
            open(lst, "wb").write(data)
        except OSError as e:
            print("list download failed (%s); using the last one" % e)
        if not os.path.exists(lst):
            sys.exit("no gallery list (offline and none cached): use --from-dir with .wa9 files")
        names = [x["name"] for x in json.load(open(lst, "rb")) if x["name"].lower().endswith(".wa9")]
        newest = {}   # the same gift run again under a new id: only the highest id is offered
        for nm in names:
            digits = "".join(ch for ch in nm.split(" ")[0] if ch.isdigit())
            if not digits:
                continue
            title = nm[len(nm.split(" ")[0]):].strip()
            if title not in newest or int(digits) > newest[title][0]:
                newest[title] = (int(digits), nm)
        for _, nm in sorted(newest.values()):
            if any(x in nm for x in ("\\", "/", "..", ":")):
                print("skip %r: unsafe name" % nm)
                continue
            path = os.path.join(cache, os.path.basename(nm))
            if not os.path.exists(path):
                try:
                    open(path, "wb").write(http(GALLERY + "/" + urllib.parse.quote(nm), True))
                except OSError as e:
                    print("skip %s: %s" % (nm, e))
                    continue
            b = open(path, "rb").read()
            if len(b) != CARD:
                print("skip %s: %d bytes" % (nm, len(b)))
                continue
            print("card %d <- %s" % (put(bcat, b), nm))
            n += 1
    print("%d card file(s) written to %s" % (n, bcat))


if __name__ == "__main__":
    main()
