#!/usr/bin/env python3
"""drv_ruamel.py — consensus-matrix driver: ruamel.yaml's composer.

Usage: python3 drv_ruamel.py <manifest> <outdir>
Read canon.h's grammar. compose_all (typ='safe', pure=True) yields the
node tree; aliases are shared node objects (object identity, cycles
marked C).
"""

import sys

from ruamel.yaml import YAML
from ruamel.yaml.nodes import MappingNode, ScalarNode, SequenceNode


def emit(node, active, out):
    nid = id(node)
    if nid in active:
        out += b"C\n"
        return
    if isinstance(node, ScalarNode):
        v = node.value.encode("utf-8")
        out += b"S%d\n" % len(v)
        out += v
        out += b"\n"
        return
    if isinstance(node, SequenceNode):
        active.add(nid)
        out += b"Q\n"
        for child in node.value:
            emit(child, active, out)
        out += b"QE\n"
        active.discard(nid)
        return
    if isinstance(node, MappingNode):
        active.add(nid)
        out += b"M\n"
        for key, value in node.value:
            emit(key, active, out)
            emit(value, active, out)
        out += b"ME\n"
        active.discard(nid)
        return
    out += b"U\n"


def parse_canon(text):
    yaml = YAML(typ="safe", pure=True)
    out = bytearray()
    for node in yaml.compose_all(text):
        out += b"D\n"
        emit(node, set(), out)
        out += b"DE\n"
    return bytes(out)


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: drv_ruamel.py <manifest> <outdir>")
    manifest, outdir = sys.argv[1], sys.argv[2]
    total = accepted = rejected = 0
    with open(manifest, "r", encoding="utf-8") as mf:
        for line in mf:
            line = line.rstrip("\n")
            if not line:
                continue
            key, _, path = line.partition("\t")
            if not path:
                continue
            total += 1
            try:
                raw = open(path, "rb").read()
                text = raw.decode("utf-8")
                canon = parse_canon(text)
                open(f"{outdir}/{key}.canon", "wb").write(canon)
                accepted += 1
            except Exception:
                open(f"{outdir}/{key}.reject", "wb").write(b"")
                rejected += 1
    sys.stderr.write(f"drv_ruamel: {total} inputs ({accepted} accept, {rejected} reject)\n")


if __name__ == "__main__":
    main()
