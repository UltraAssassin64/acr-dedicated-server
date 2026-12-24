#!/usr/bin/env python3
"""Reads src/services/rules.txt, the list of the game's rules, for the other tools, and writes it as
src/services/rules_table.inc for the server. Usage: rules_gen.py [--check]"""
import os
import sys

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(HERE, "src", "services", "rules.txt")
OUTPUT = os.path.join(HERE, "src", "services", "rules_table.inc")
UNITS = "smnptMxo%"


def rule_id(key):
    """As rule_id in src/services/rules.cpp and client/injector/rules.cpp."""
    h = 7
    for c in key:
        h = (h * 131 + ord(c)) % 2147483629
    return h


def lines():
    with open(SOURCE, encoding="ascii") as f:
        return [s for s in (line.strip() for line in f) if s and not s.startswith("#")]


def read():
    """(modes [(key, engine, id, title)], abilities [(key, index, id in the menus)], pages {name: [(key, unit, low, high, title)]})"""
    modes, abilities, pages, page = [], [], {}, None
    for line in lines():
        if line.startswith("["):
            page = pages.setdefault(line.strip("[]"), [])
        elif page is None:
            w = line.split(None, 4)
            if w[0] == "mode":
                modes.append((w[1], w[2], int(w[3]), w[4]))
            else:
                abilities.append((w[1], int(w[2]), w[3]))
        else:
            f = [x.strip() for x in line.split("|")]
            low, high = f[2].split()
            if f[1] != "on" and (f[1][0] not in UNITS or f[1][1:] not in ("", "0", "1", "2")):
                raise SyntaxError("unit " + line)
            scale = 10 ** int(f[1][1:] or 0) if f[1] != "on" else 1
            page.append((f[0], f[1], round(float(low) * scale), round(float(high) * scale), f[3]))
    return modes, abilities, pages


def main():
    modes, abilities, pages = read()
    keys = []
    for name, rules in pages.items():
        if name.startswith("mode."):
            keys += ["mode.%s.%s" % (m[0], r[0]) for m in modes for r in rules]
        elif name == "ability":
            keys += ["ability.%s.%s" % (a[0], r[0]) for a in abilities for r in rules]
        elif name == "level":
            keys += ["level.%d" % n for n in range(2, 51)]
        else:
            keys += [r[0] for r in rules]
    ids = {rule_id(k) for k in keys}
    if len(ids) != len(keys):
        raise SystemExit("two rules have the same name or number")
    text = "// Made by tools/rules_gen.py from rules.txt\n" + "".join('"%s",\n' % line.replace('"', '\\"') for line in lines())
    if "--check" in sys.argv:
        with open(OUTPUT, encoding="ascii") as f:
            if f.read() != text:
                raise SystemExit("rules_table.inc is out of date: run tools/rules_gen.py")
        print("ok: %d rules" % len(keys))
        return
    with open(OUTPUT, "w", encoding="ascii", newline="\n") as f:
        f.write(text)
    print("%d rules" % len(keys))


if __name__ == "__main__":
    main()
