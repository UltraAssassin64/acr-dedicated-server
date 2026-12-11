#!/usr/bin/env python3
"""Writes manifest.txt for a folder of client files, for hosting them on any static web server
(nginx, GitHub Pages, S3...) instead of acr-dedicated's built-in /acr/client/ route.

  python3 tools/make_client_manifest.py <folder> --host 203.0.113.5 [--name "My server"]
      [--acrmp-sha256 <hex> ...] [--game-file ACRMP.exe=https://example.org/ACRMP.exe]

Players then run:  acr-launcher setup https://example.org/acr/client/manifest.txt
--game-file adds a file only you may have the right to share (the launcher asks before using it);
the file must exist locally so its hash and size can be recorded."""
import argparse, hashlib, os, sys

PROTECTED = (".exe", ".forge", ".bik", ".pck", ".bnk")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder")
    ap.add_argument("--host", required=True, help="address the injector sends the game to")
    ap.add_argument("--name", default="")
    ap.add_argument("--acrmp-sha256", action="append", default=[])
    ap.add_argument("--game-file", action="append", default=[], help="PATH=URL, PATH relative to the folder")
    a = ap.parse_args()
    lines = ["# acr-dedicated-server client manifest", "format = 1"]
    if a.name:
        lines.append("name = " + a.name)
    lines.append("server_host = " + a.host)
    lines += ["acrmp_sha256 = " + h.lower() for h in a.acrmp_sha256]
    game = dict(g.split("=", 1) for g in a.game_file)
    for root, _, files in os.walk(a.folder):
        for fn in sorted(files):
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, a.folder).replace(os.sep, "/")
            if rel == "manifest.txt" or rel in ("acr-client.ini", "acr-launcher.ini"):
                continue
            size, digest = os.path.getsize(full), sha256(full)
            if rel in game:
                lines.append("game_file = %s %s %d %s" % (rel, digest, size, game.pop(rel)))
            elif rel.lower().endswith(PROTECTED):
                print("skipping %s: game files need --game-file %s=<url>" % (rel, rel), file=sys.stderr)
            else:
                lines.append("file = %s %s %d" % (rel, digest, size))
    if game:
        sys.exit("--game-file not found in the folder: " + ", ".join(game))
    out = os.path.join(a.folder, "manifest.txt")
    with open(out, "w", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print("wrote " + out)


if __name__ == "__main__":
    main()
