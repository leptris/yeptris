#!/usr/bin/env python3
"""gen-grammar-corpus.py — deterministic, seedable YAML 1.2 grammar-derived
differential corpus (issue #1980).

Walks the YAML 1.2.2 grammar productions (docs/spec/yaml-1.2.2.md) and
composes inputs across a production x context matrix: block vs flow
context, indentation depth, nested collections, anchor/alias/tag
attachment, scalar forms (plain / single / double / literal / folded),
document markers (`---`, `...`), directives and comments.

The matrix is the cross product of the productions below and the
contexts each production applies in (documented in docs/GRAMMAR-GEN.md;
grammar citations from docs/spec/yaml-grammar-citations.md). Every
generated input is tagged with the one cell it exercises; the manifest
(`manifest.json`) carries the full matrix and the per-input sha256.

Determinism: the per-cell RNG is seeded from
`"<seed>|<production>|<context>|<round>"` (random.Random's stable string
seeding), and a run emits the cells in a fixed order, one per cell per
round — identical seeds give byte-identical corpora and manifests.

Usage:
  gen-grammar-corpus.py --seed 1980 --count 0 --out DIR
      (count 0 = one input per matrix cell; rounds of the cell order
       follow when count > cells)
  gen-grammar-corpus.py --selftest
      (proves seed determinism, seed sensitivity and full-matrix
       coverage in a temporary directory)
  gen-grammar-corpus.py --list-cells
"""
import argparse
import hashlib
import json
import os
import random
import shutil
import sys
import tempfile

SPEC = "YAML 1.2.2"

# ---- matrix: contexts ------------------------------------------------

# Placement contexts for node productions: where the node under test sits
# in the document (and which surrounding grammar context exercises it).
NODE_CONTEXTS = [
    ("root", "node is the bare-document root [207]"),
    ("block-map", "value of a block mapping implicit entry [192]"),
    ("block-seq", "entry of a block sequence [184]"),
    ("nested", "value at block nesting depth 2 (outer: / inner:)"),
    ("deep", "value at block nesting depth 4 (a/b/c/d)"),
    ("flow-seq", "entry of a flow sequence [138] (flow node required)"),
    ("flow-map", "value of a flow mapping [141] (flow node required)"),
    ("explicit-key", "explicit block mapping key [190]"),
    ("anchored", "anchored node with an alias reference [101]+[104]"),
    ("tagged", "node carrying a tag property [97]"),
    ("explicit-doc", "explicit document after c-directives-end [203]/[208]"),
    ("multi-doc", "second document after c-document-end [204]+[203]"),
    ("directive-led", "document after a ns-yaml-directive [86]"),
    ("comment-led", "document after a l-document-prefix comment [202]"),
]

# Document-shape contexts for document-level productions: what the
# document/stream around the production looks like.
DOC_CONTEXTS = [
    ("root", "plain-scalar document content"),
    ("block-map", "block mapping document content"),
    ("block-seq", "block sequence document content"),
    ("flow-map", "flow mapping document content"),
    ("explicit-doc", "explicit document markers and a two-document stream"),
    ("multi-doc", "second document in the stream"),
    ("tagged", "tagged node document content"),
    ("comment-led", "comment-led / comment-suffixed document"),
]

ALL_NODE_CTXS = [c for c, _ in NODE_CONTEXTS]
NO_FLOW_CTXS = [c for c in ALL_NODE_CTXS if c not in ("flow-seq", "flow-map")]
ALL_DOC_CTXS = [c for c, _ in DOC_CONTEXTS]

# ---- matrix: productions ---------------------------------------------
# id, rule, cite, kind (node|document), contexts.
# Flow-safe node productions apply in every placement context; block-only
# productions (block collections, block scalars) cannot appear in a flow
# collection ([139]/[110] flow-node) and exclude the flow contexts;
# tag-property excludes `tagged` (two tag properties on one node is not
# c-ns-properties [96]); empty-node excludes `flow-seq` (a flow sequence
# entry is required to be a node, [138]).
PRODUCTIONS = [
    ("plain-single", "ns-plain-one-line", "[133] ([126] ns-plain-first, [130] ns-plain-char)", "node", ALL_NODE_CTXS),
    ("plain-multi", "ns-plain-multi-line", "[135] ([134] s-ns-plain-next-line)", "node", ALL_NODE_CTXS),
    ("single-quoted", "c-single-quoted", "[120] ([125] nb-single-multi-line, [117] c-quoted-quote)", "node", ALL_NODE_CTXS),
    ("double-quoted", "c-double-quoted", "[109] ([62] c-ns-esc-char, [112] s-double-escaped)", "node", ALL_NODE_CTXS),
    ("literal-block", "c-l+literal", "[170] ([162] c-b-block-header, [163] c-indentation-indicator)", "node", NO_FLOW_CTXS),
    ("folded-block", "c-l+folded", "[174] ([162] c-b-block-header, [164] c-chomping-indicator)", "node", NO_FLOW_CTXS),
    ("flow-seq", "c-flow-sequence", "[137] ([138] ns-s-flow-seq-entries, [139] ns-flow-seq-entry)", "node", ALL_NODE_CTXS),
    ("flow-map", "c-flow-mapping", "[140] ([141] ns-s-flow-map-entries)", "node", ALL_NODE_CTXS),
    ("flow-explicit-key", "ns-flow-map-explicit-entry", "[143] ([150] ns-flow-pair)", "node", ALL_NODE_CTXS),
    ("flow-empty-value", "c-ns-flow-map-separate-value", "[147] (e-node value; [143] explicit empty pair) [145]", "node", ALL_NODE_CTXS),
    ("flow-empty-key", "c-ns-flow-map-empty-key-entry", "[146] ([147] separate value; [150] ns-flow-pair; Example 7.17)", "node", ALL_NODE_CTXS),
    ("block-seq", "c-l-block-seq-entry", "[184] ([183] l+block-sequence, [186] ns-l-compact-sequence)", "node", NO_FLOW_CTXS),
    ("block-map", "ns-l-block-map-implicit-entry", "[192] ([194] c-l-block-map-implicit-value)", "node", NO_FLOW_CTXS),
    ("block-explicit-key", "c-l-block-map-explicit-entry", "[189] ([190] explicit key, [191] explicit value)", "node", NO_FLOW_CTXS),
    ("compact-nested", "ns-l-compact-mapping", "[195] ([186] ns-l-compact-sequence, [185] s-l+block-indented)", "node", NO_FLOW_CTXS),
    ("anchor-alias", "c-ns-anchor-property", "[101]+[104] c-ns-alias-node ([102] ns-anchor-char [103])", "node", ALL_NODE_CTXS),
    ("tag-property", "c-ns-tag-property", "[97] ([98] verbatim, [99] shorthand, [100] non-specific)", "node",
     [c for c in ALL_NODE_CTXS if c != "tagged"]),
    ("empty-node", "e-scalar", "[105]+[106] e-node", "node",
     [c for c in ALL_NODE_CTXS if c != "flow-seq"]),
    ("directive-yaml", "ns-yaml-directive", "[86] ([87] ns-yaml-version, [82] l-directive)", "document", ALL_DOC_CTXS),
    ("directive-tag", "ns-tag-directive", "[88] ([89] c-tag-handle, [93] ns-tag-prefix)", "document", ALL_DOC_CTXS),
    ("doc-explicit", "l-explicit-document", "[208] ([203] c-directives-end)", "document", ALL_DOC_CTXS),
    ("doc-end", "l-document-suffix", "[205] ([204] c-document-end)", "document", ALL_DOC_CTXS),
    ("comment-prefix", "l-document-prefix", "[202] ([77] s-b-comment, [78] l-comment)", "document", ALL_DOC_CTXS),
]

WORDS = ("alpha bravo charlie delta echo foxtrot golf hotel india juliet "
         "kilo lima mike november oscar papa quebec romeo sierra tango").split()

PLAIN_LITERALS = ("42", "-7", "0o17", "1.5e3", "2026-12-30", "http://example.com/x",
                  "a:b", "v1.2.3", "3.14", "yes", "null", "~", "true")


def word(rng):
    return rng.choice(WORDS)


def plain_atom(rng):
    """A one-line plain scalar safe in both block and flow context
    (ns-plain-one-line [133]; no flow indicator, no `: `, no ` #`)."""
    roll = rng.randrange(6)
    if roll == 0:
        return word(rng)
    if roll == 1:
        return word(rng) + "-" + word(rng)
    if roll == 2:
        return word(rng) + "_" + str(rng.randrange(100))
    if roll == 3:
        return rng.choice(PLAIN_LITERALS)
    if roll == 4:
        return word(rng) + "." + str(rng.randrange(10))
    return word(rng) + "/" + word(rng)


def single_quoted_atom(rng, multiline=True):
    roll = rng.randrange(6)
    if roll == 0:
        return "'" + plain_atom(rng) + "'"
    if roll == 1:
        return "'it''s " + word(rng) + "'"
    if roll == 2:
        return "'" + word(rng) + ": " + word(rng) + " # " + word(rng) + "'"
    if roll == 3:
        if multiline:
            return "'" + word(rng) + "\n  " + word(rng) + "'"
        return "'[" + word(rng) + ", {" + word(rng) + "}]'"
    if roll == 4:
        return "''" if rng.random() < 0.35 else "'  spaced " + word(rng) + "  '"
    return "'" + word(rng) + " ''" + word(rng) + "'' tail'"


def double_quoted_atom(rng, multiline=True):
    roll = rng.randrange(9)
    if roll == 0:
        return '"' + word(rng) + '"'
    if roll == 1:
        return '"' + word(rng) + ' \\"' + word(rng) + '\\""'
    if roll == 2:
        return '"tab\\there \\u00e9 \\x41 \\n"'
    if roll == 3:
        return '"slash \\\\ and \\/ and \\"q\\""'
    if roll == 4:
        if multiline:
            return '"' + word(rng) + "\n  " + word(rng) + '"'
        return '"' + word(rng) + '\\n' + word(rng) + '"'
    if roll == 5:
        if multiline:
            return '"' + word(rng) + "\\\n  " + word(rng) + '"'
        return '"escaped ' + word(rng) + '"'
    if roll == 6:
        return '""'
    if roll == 7:
        return '"a: b # c [d, e] {f: g}"'
    return '"' + word(rng) + " " + word(rng) + '"'


def flow_atom(rng):
    """A strictly one-line flow-safe scalar."""
    roll = rng.randrange(5)
    if roll == 0:
        return plain_atom(rng)
    if roll == 1:
        return single_quoted_atom(rng, multiline=False)
    if roll == 2:
        return double_quoted_atom(rng, multiline=False)
    if roll == 3:
        return str(rng.randrange(-99, 100))
    return plain_atom(rng) + "-" + str(rng.randrange(10))


def scalar_atom(rng):
    """A one-line scalar of any scalar style."""
    roll = rng.randrange(4)
    if roll == 0:
        return plain_atom(rng)
    if roll == 1:
        return single_quoted_atom(rng, multiline=False)
    if roll == 2:
        return double_quoted_atom(rng, multiline=False)
    return str(rng.randrange(-99, 100))


# ---- node model ------------------------------------------------------
#
# inline: flow-safe spelling (may carry newlines whose continuation lines
#         are indented relative to the node's base column 0); None when
#         the production is block-only.
# block:  list of lines at column 0 (None = the inline spelling is used).
# first_inline: the block's first line may ride after `key: ` / `- ` / `? `.
# kind:   scalar | seq | map | empty (selects the tag for the `tagged` context).
# empty:   the e-node: rendered as an absent node.

class Node(object):
    __slots__ = ("inline", "block", "first_inline", "kind", "empty")

    def __init__(self, inline=None, block=None, first_inline=True, kind="scalar", empty=False):
        self.inline = inline
        self.block = block
        self.first_inline = first_inline
        self.kind = kind
        self.empty = empty

    def lines(self):
        if self.block is not None:
            return list(self.block)
        return self.inline.split("\n")


def indent_lines(lines, width):
    pad = " " * width
    return [pad + ln if ln != "" else "" for ln in lines]


def wrap_indented(text, width):
    lines = text.rstrip("\n").split("\n")
    return "".join(ln + "\n" for ln in indent_lines(lines, width))


# ---- node productions ------------------------------------------------

def gen_plain_single(rng):
    return Node(inline=plain_atom(rng), kind="scalar")


def gen_plain_multi(rng):
    lines = [plain_atom(rng)]
    for _ in range(rng.randrange(1, 3)):
        lines.append("  " + plain_atom(rng))
    return Node(inline="\n".join(lines), kind="scalar")


def gen_single_quoted(rng):
    return Node(inline=single_quoted_atom(rng), kind="scalar")


def gen_double_quoted(rng):
    return Node(inline=double_quoted_atom(rng), kind="scalar")


def gen_block_scalar(rng, indicator):
    chomp = rng.choice(["", "-", "+"])
    ind = rng.choice(["", "1", "2", "3"])
    if rng.random() < 0.5:
        header = indicator + ind + chomp
    else:
        header = indicator + chomp + ind
    body_indent = int(ind) if ind else 2
    lines = []
    for _ in range(rng.randrange(1, 4)):
        if rng.random() < 0.2:
            lines.append("")
            continue
        text = word(rng)
        if rng.random() < 0.5:
            text += " " + word(rng)
        if rng.random() < 0.25:
            text += " " + word(rng)
        lines.append(" " * body_indent + text)
    if chomp == "+" and rng.random() < 0.4:
        lines.append("")
    if rng.random() < 0.4:
        header += " # " + word(rng)
    return Node(inline=None, block=[header] + lines, first_inline=True, kind="scalar")


def flow_entries(rng, n):
    return [flow_atom(rng) for _ in range(n)]


def gen_flow_seq(rng):
    if rng.random() < 0.15:
        entries = []
    else:
        entries = flow_entries(rng, rng.randrange(1, 4))
        if rng.random() < 0.3:
            entries.append("[" + ", ".join(flow_entries(rng, 2)) + "]")
        if rng.random() < 0.2:
            entries.append("{" + word(rng) + ": " + flow_atom(rng) + "}")
    trailing = bool(entries) and rng.random() < 0.3
    inline = "[" + ", ".join(entries) + (", " if trailing else "") + "]"
    block = None
    if rng.random() < 0.5:
        block = ["["]
        for i, e in enumerate(entries):
            comma = "," if (i < len(entries) - 1 or trailing) else ""
            block.append("  " + e + comma)
        block.append("  ]")
    return Node(inline=inline, block=block, first_inline=True, kind="seq")


def gen_flow_map(rng):
    entries = []
    if rng.random() >= 0.15:
        for _ in range(rng.randrange(1, 4)):
            k = word(rng) if rng.random() < 0.7 else single_quoted_atom(rng, multiline=False)
            roll = rng.randrange(5)
            if roll == 0:
                v = flow_atom(rng)
            elif roll == 1:
                v = "[" + ", ".join(flow_entries(rng, 2)) + "]"
            elif roll == 2:
                v = "{" + word(rng) + ": " + flow_atom(rng) + "}"
            else:
                v = flow_atom(rng)
            entries.append(k + ": " + v)
    trailing = bool(entries) and rng.random() < 0.3
    inline = "{" + ", ".join(entries) + (", " if trailing else "") + "}"
    block = None
    if rng.random() < 0.5:
        block = ["{"]
        for i, e in enumerate(entries):
            comma = "," if (i < len(entries) - 1 or trailing) else ""
            block.append("  " + e + comma)
        block.append("  }")
    return Node(inline=inline, block=block, first_inline=True, kind="map")


def gen_flow_explicit_key(rng):
    k1, k2 = word(rng), word(rng)
    v1, v2 = flow_atom(rng), flow_atom(rng)
    roll = rng.randrange(4)
    if roll == 0:
        inline = "{? " + k1 + ": " + v1 + ", ? " + k2 + " : " + v2 + "}"
    elif roll == 1:
        inline = "{? " + k1 + " : " + v1 + ", ? " + k2 + "}"
    elif roll == 2:
        inline = "[? " + k1 + ": " + v1 + "]"
    else:
        inline = "{? " + k1 + ": " + v1 + ", ? }"
    return Node(inline=inline, kind="map")


def gen_flow_empty_value(rng):
    k1, k2 = word(rng), word(rng)
    v1 = flow_atom(rng)
    roll = rng.randrange(5)
    if roll == 0:
        inline = "{" + k1 + ": , " + k2 + ": " + v1 + "}"
    elif roll == 1:
        inline = "{" + k1 + ": }"
    elif roll == 2:
        inline = "{" + k1 + ": " + v1 + ", " + k2 + ": , }"
    elif roll == 3:
        inline = "{? , " + k1 + ": " + v1 + "}"
    else:
        inline = "{? " + k1 + " : , " + k2 + ": " + v1 + "}"
    return Node(inline=inline, kind="map")


def gen_flow_empty_key(rng):
    k1, k2 = word(rng), word(rng)
    v1, v2 = flow_atom(rng), flow_atom(rng)
    roll = rng.randrange(4)
    if roll == 0:
        inline = "{: " + v1 + ", " + k1 + ": " + v2 + "}"
    elif roll == 1:
        inline = "{" + k1 + ": " + v1 + ", : " + v2 + "}"
    elif roll == 2:
        inline = "[: " + v1 + "]"
    else:
        inline = "[" + k1 + ": " + v1 + ", : " + v2 + "]"
    return Node(inline=inline, kind="map")


def gen_block_seq(rng):
    lines = []
    for _ in range(rng.randrange(2, 5)):
        roll = rng.randrange(5)
        if roll == 0:
            lines.append("- " + plain_atom(rng))
        elif roll == 1:
            lines.append("- " + scalar_atom(rng))
        elif roll == 2:
            lines.append("- [" + flow_atom(rng) + ", " + flow_atom(rng) + "]")
        elif roll == 3:
            lines.append("- " + word(rng))
            lines.append("  " + word(rng))
        else:
            lines.append("-")
            lines.append("  - " + flow_atom(rng))
            lines.append("  - " + flow_atom(rng))
    return Node(inline=None, block=lines, first_inline=False, kind="seq")


def gen_block_map(rng):
    lines = []
    for _ in range(rng.randrange(2, 5)):
        k = word(rng)
        roll = rng.randrange(5)
        if roll == 0:
            lines.append(k + ": " + plain_atom(rng))
        elif roll == 1:
            lines.append(k + ": " + scalar_atom(rng))
        elif roll == 2:
            lines.append(k + ":")
            lines.append("  - " + flow_atom(rng))
            lines.append("  - " + flow_atom(rng))
        elif roll == 3:
            lines.append(k + ": [" + flow_atom(rng) + ", " + flow_atom(rng) + "]")
        else:
            lines.append(k + ": " + word(rng))
            lines.append("  " + word(rng))
    return Node(inline=None, block=lines, first_inline=False, kind="map")


def gen_block_explicit_key(rng):
    lines = []
    for _ in range(rng.randrange(1, 3)):
        roll = rng.randrange(4)
        k = word(rng)
        v = flow_atom(rng)
        if roll == 0:
            lines.append("? " + plain_atom(rng))
            lines.append(": " + v)
        elif roll == 1:
            lines.append("? |")
            lines.append("  " + word(rng) + " key")
            lines.append(": " + v)
        elif roll == 2:
            lines.append("? " + k)
            lines.append(": - " + v)
            lines.append("  - " + word(rng))
        else:
            lines.append("? " + k + ": " + v)
            lines.append(": {" + word(rng) + ": " + flow_atom(rng) + "}")
    return Node(inline=None, block=lines, first_inline=False, kind="map")


def gen_compact_nested(rng):
    lines = []
    for _ in range(rng.randrange(1, 3)):
        lines.append("- " + word(rng) + ": " + flow_atom(rng))
        lines.append("  " + word(rng) + ": " + flow_atom(rng))
    lines.append("- - " + flow_atom(rng))
    lines.append("  - " + flow_atom(rng))
    if rng.random() < 0.5:
        lines.append("- ? " + word(rng) + " key")
        lines.append("  : " + flow_atom(rng))
    return Node(inline=None, block=lines, first_inline=False, kind="seq")


def gen_anchor_alias(rng):
    name = rng.choice(["a", "x", "anchor1", "n2", "ref_" + str(rng.randrange(9))])
    val = scalar_atom(rng)
    roll = rng.randrange(3)
    if roll == 0:
        block = ["anchor: &" + name + " " + val, "ref: *" + name]
        inline = "{anchor: &" + name + " " + val + ", ref: *" + name + "}"
    elif roll == 1:
        e1, e2 = flow_atom(rng), flow_atom(rng)
        block = ["anchor: &" + name, "  - " + e1, "  - " + e2, "ref: *" + name]
        inline = "{anchor: &" + name + " [" + e1 + ", " + e2 + "], ref: *" + name + "}"
    else:
        k1, k2 = word(rng), word(rng)
        e1, e2 = flow_atom(rng), flow_atom(rng)
        block = ["anchor: &" + name, "  " + k1 + ": " + e1, "  " + k2 + ": " + e2,
                 "ref: *" + name]
        inline = ("{anchor: &" + name + " {" + k1 + ": " + e1 + ", " + k2 + ": " + e2 +
                  "}, ref: *" + name + "}")
    return Node(inline=inline, block=block, first_inline=False, kind="map")


def gen_tag_property(rng):
    roll = rng.randrange(3)
    if roll == 0:
        tag = rng.choice(["!!str", "!custom", "!<tag:example.com,2000:app/tag>", "!"])
        return Node(inline=tag + " " + scalar_atom(rng), kind="scalar")
    entries = "[" + ", ".join(flow_entries(rng, 2)) + "]"
    tag = rng.choice(["!!seq", "!custom", "!<tag:example.com,2000:app/list>"])
    if roll == 1:
        return Node(inline=tag + " " + entries, kind="seq")
    block = [tag, "- " + flow_atom(rng), "- " + flow_atom(rng)]
    return Node(inline=tag + " " + entries, block=block, first_inline=False, kind="seq")


def gen_empty_node(rng):
    return Node(inline="", first_inline=True, kind="empty", empty=True)


NODE_GENERATORS = {
    "plain-single": gen_plain_single,
    "plain-multi": gen_plain_multi,
    "single-quoted": gen_single_quoted,
    "double-quoted": gen_double_quoted,
    "literal-block": lambda rng: gen_block_scalar(rng, "|"),
    "folded-block": lambda rng: gen_block_scalar(rng, ">"),
    "flow-seq": gen_flow_seq,
    "flow-map": gen_flow_map,
    "flow-explicit-key": gen_flow_explicit_key,
    "flow-empty-value": gen_flow_empty_value,
    "flow-empty-key": gen_flow_empty_key,
    "block-seq": gen_block_seq,
    "block-map": gen_block_map,
    "block-explicit-key": gen_block_explicit_key,
    "compact-nested": gen_compact_nested,
    "anchor-alias": gen_anchor_alias,
    "tag-property": gen_tag_property,
    "empty-node": gen_empty_node,
}

TAGS_BY_KIND = {
    "scalar": ["!!str", "!custom", "!<tag:example.com,2000:app/tag>", "!"],
    "seq": ["!!seq", "!custom", "!<tag:example.com,2000:app/list>"],
    "map": ["!!map", "!custom", "!<tag:example.com,2000:app/map>"],
    "empty": ["!!str", "!custom"],
}


def root_text(node):
    if node.empty:
        return ""
    return "\n".join(node.lines()) + "\n"


def block_map_text(node, key):
    if node.empty:
        return key + ":\n"
    lines = node.lines()
    if node.first_inline:
        return key + ": " + "\n".join(lines) + "\n"
    return key + ":\n" + "".join(ln + "\n" for ln in indent_lines(lines, 2))


def block_seq_text(node):
    if node.empty:
        return "-\n"
    lines = node.lines()
    if node.first_inline:
        return "- " + "\n".join(lines) + "\n"
    return "-\n" + "".join(ln + "\n" for ln in indent_lines(lines, 2))


def place_node(node, ctx, rng):
    if ctx == "root":
        return root_text(node)
    if ctx == "block-map":
        return block_map_text(node, word(rng))
    if ctx == "block-seq":
        return block_seq_text(node)
    if ctx == "nested":
        return "outer:\n" + wrap_indented(block_map_text(node, word(rng)), 2)
    if ctx == "deep":
        return "a:\n  b:\n    c:\n" + wrap_indented(block_map_text(node, word(rng)), 6)
    if ctx == "flow-seq":
        return "[" + flow_atom(rng) + ", " + node.inline + ", " + flow_atom(rng) + "]\n"
    if ctx == "flow-map":
        return ("{" + word(rng) + ": " + flow_atom(rng) + ", " + word(rng) + ": " +
                node.inline + "}\n")
    if ctx == "explicit-key":
        if node.empty:
            return "?\n: " + flow_atom(rng) + "\n"
        lines = node.lines()
        if node.first_inline:
            body = "? " + "\n".join(lines) + "\n"
        else:
            body = "?\n" + "".join(ln + "\n" for ln in indent_lines(lines, 2))
        return body + ": " + flow_atom(rng) + "\n"
    if ctx == "anchored":
        if node.empty:
            name = rng.choice(["a", "x", "n2"])
            return "anchor: &" + name + "\nref: *" + name + "\n"
        lines = node.lines()
        if node.first_inline:
            body = "anchor: &a " + "\n".join(lines) + "\n"
        else:
            body = "anchor: &a\n" + "".join(ln + "\n" for ln in indent_lines(lines, 2))
        return body + "ref: *a\n"
    if ctx == "tagged":
        tag = rng.choice(TAGS_BY_KIND[node.kind])
        if node.empty:
            return "tagged: " + tag + "\n"
        lines = node.lines()
        if node.first_inline:
            return "tagged: " + tag + " " + "\n".join(lines) + "\n"
        return "tagged: " + tag + "\n" + "".join(ln + "\n" for ln in indent_lines(lines, 2))
    if ctx == "explicit-doc":
        return "---\n" + root_text(node)
    if ctx == "multi-doc":
        return "---\n" + word(rng) + ": 1\n...\n---\n" + root_text(node)
    if ctx == "directive-led":
        return "%YAML 1.2\n---\n" + root_text(node)
    if ctx == "comment-led":
        return "# " + word(rng) + " comment\n\n" + root_text(node)
    raise ValueError("unknown node context: " + ctx)


# ---- document-level productions --------------------------------------

def doc_content(ctx, rng):
    if ctx == "root":
        return plain_atom(rng)
    if ctx == "block-map":
        return word(rng) + ": 1\n" + word(rng) + ": " + plain_atom(rng)
    if ctx == "block-seq":
        return "- " + plain_atom(rng) + "\n- " + flow_atom(rng)
    if ctx == "flow-map":
        return "{" + word(rng) + ": 1, " + word(rng) + ": " + flow_atom(rng) + "}"
    raise ValueError("no plain content for context: " + ctx)


def doc_yaml_directive(ctx, rng):
    ver = rng.choice(["1.2", "1.2", "1.1"])
    if ctx == "explicit-doc":
        return ("%YAML " + ver + "\n---\n" + plain_atom(rng) + "\n...\n---\n" +
                plain_atom(rng) + "\n")
    if ctx == "multi-doc":
        return ("%YAML " + ver + "\n---\n" + word(rng) + ": 1\n...\n%YAML " + ver +
                "\n---\n" + word(rng) + ": 2\n")
    if ctx == "tagged":
        return "%YAML " + ver + "\n---\n!custom " + plain_atom(rng) + "\n"
    if ctx == "comment-led":
        return ("# leading comment\n%YAML " + ver + " # version directive\n---\n" +
                plain_atom(rng) + "\n")
    return "%YAML " + ver + "\n---\n" + doc_content(ctx, rng) + "\n"


def doc_tag_directive(ctx, rng):
    handle, prefix, use = rng.choice([
        ("!e!", "tag:example.com,2000:app/", "!e!alpha"),
        ("!e!", "tag:example.com,2000:app/", "!e!tag"),
        ("!m!", "!local-", "!m!thing"),
        ("!", "tag:example.com,2000:app/", "!alpha"),
    ])
    tag = "%TAG " + handle + " " + prefix

    def content(node_tag):
        if ctx == "root":
            return node_tag + " " + plain_atom(rng)
        if ctx == "block-map":
            return word(rng) + ": " + node_tag + " " + plain_atom(rng)
        if ctx == "block-seq":
            return "- " + node_tag + " " + plain_atom(rng) + "\n- " + flow_atom(rng)
        if ctx == "flow-map":
            return "{" + word(rng) + ": " + node_tag + " " + flow_atom(rng) + "}"
        raise ValueError(ctx)

    if ctx == "explicit-doc":
        return (tag + "\n---\n" + use + " " + plain_atom(rng) + "\n...\n---\n" +
                plain_atom(rng) + "\n")
    if ctx == "multi-doc":
        return (tag + "\n---\n" + use + " 1\n...\n" + tag + "\n---\n" + use + " 2\n")
    if ctx == "tagged":
        return tag + "\n---\n" + use + " " + plain_atom(rng) + "\n"
    if ctx == "comment-led":
        return "# leading\n" + tag + " # handle comment\n---\n" + use + " " + plain_atom(rng) + "\n"
    return tag + "\n---\n" + content(use) + "\n"


def doc_explicit(ctx, rng):
    if ctx == "explicit-doc":
        return "---\n...\n---\n" + plain_atom(rng) + "\n...\n"
    if ctx == "multi-doc":
        return ("---\n" + word(rng) + ": 1\n---\n" + word(rng) + ": " + flow_atom(rng) + "\n")
    if ctx == "tagged":
        return "---\n!!str " + plain_atom(rng) + "\n"
    if ctx == "comment-led":
        return "# leading\n---\n" + plain_atom(rng) + "\n"
    return "---\n" + doc_content(ctx, rng) + "\n"


def doc_end(ctx, rng):
    if ctx == "explicit-doc":
        return "---\n" + plain_atom(rng) + "\n...\n"
    if ctx == "multi-doc":
        return (plain_atom(rng) + "\n...\n---\n" + word(rng) + ": " + flow_atom(rng) + "\n")
    if ctx == "tagged":
        return "!!str " + plain_atom(rng) + "\n...\n"
    if ctx == "comment-led":
        return "# leading\n" + plain_atom(rng) + "\n... # suffix comment\n# trailing\n"
    return doc_content(ctx, rng) + "\n...\n"


def doc_comment(ctx, rng):
    if ctx == "root":
        return "# " + word(rng) + " comment\n\n" + plain_atom(rng) + "\n"
    if ctx == "block-map":
        return ("# leading\n# second line\n\n" + word(rng) + ": 1 # trailing\n" +
                word(rng) + ": " + plain_atom(rng) + "\n")
    if ctx == "block-seq":
        return "# leading\n- " + plain_atom(rng) + " # trailing\n- " + flow_atom(rng) + "\n"
    if ctx == "flow-map":
        return "# leading\n{" + word(rng) + ": 1} # trailing\n"
    if ctx == "explicit-doc":
        return "# leading\n---\n" + plain_atom(rng) + "\n"
    if ctx == "multi-doc":
        return ("# leading\n" + word(rng) + ": 1\n...\n# between docs\n---\n" +
                plain_atom(rng) + "\n")
    if ctx == "tagged":
        return "# leading\n!!str " + plain_atom(rng) + "\n"
    if ctx == "comment-led":
        return "# one\n# two\n\n# three\n" + plain_atom(rng) + " # inline\n"
    raise ValueError(ctx)


DOC_GENERATORS = {
    "directive-yaml": doc_yaml_directive,
    "directive-tag": doc_tag_directive,
    "doc-explicit": doc_explicit,
    "doc-end": doc_end,
    "comment-prefix": doc_comment,
}


# ---- matrix & generation --------------------------------------------

def matrix_cells():
    """The canonical cell list: (cell_id, production, context, rule, cite, kind)."""
    cells = []
    for pid, rule, cite, kind, ctxs in PRODUCTIONS:
        for ctx in ctxs:
            cells.append({
                "id": pid + "@" + ctx,
                "production": pid,
                "context": ctx,
                "rule": rule,
                "cite": cite,
                "kind": kind,
            })
    return cells


def matrix_manifest():
    return {
        "generator": "gen-grammar-corpus.py",
        "spec": SPEC,
        "productions": [
            {"id": pid, "rule": rule, "cite": cite, "kind": kind, "contexts": list(ctxs)}
            for pid, rule, cite, kind, ctxs in PRODUCTIONS
        ],
        "contexts": {
            "node": [{"id": c, "description": d} for c, d in NODE_CONTEXTS],
            "document": [{"id": c, "description": d} for c, d in DOC_CONTEXTS],
        },
        "cells": matrix_cells(),
    }


def generate(seed=1980, count=0, out_dir=None):
    """Generate the corpus into out_dir; returns the manifest dict.

    count 0 = one input per matrix cell. Each round covers the full cell
    order; per-cell RNG seeded from "<seed>|<production>|<context>|<round>".
    """
    cells = matrix_cells()
    total = len(cells) if count in (0, None) else count
    if total < 1:
        raise ValueError("count must be >= 1 (or 0 for one per cell)")
    if out_dir is not None:
        os.makedirs(out_dir, exist_ok=True)
    inputs = []
    for i in range(total):
        cell = cells[i % len(cells)]
        rnd = i // len(cells)
        rng = random.Random("%d|%s|%s|%d" % (seed, cell["production"], cell["context"], rnd))
        if cell["kind"] == "node":
            node = NODE_GENERATORS[cell["production"]](rng)
            text = place_node(node, cell["context"], rng)
        else:
            text = DOC_GENERATORS[cell["production"]](cell["context"], rng)
        data = text.encode("utf-8")
        name = "%04d-%s@%s%s.in" % (i, cell["production"], cell["context"],
                                    ("-r%d" % rnd) if rnd else "")
        if out_dir is not None:
            with open(os.path.join(out_dir, name), "wb") as f:
                f.write(data)
        inputs.append({
            "file": name,
            "cell": cell["id"],
            "production": cell["production"],
            "context": cell["context"],
            "round": rnd,
            "bytes": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
        })
    manifest = matrix_manifest()
    manifest["seed"] = seed
    manifest["count"] = total
    manifest["inputs"] = inputs
    if out_dir is not None:
        with open(os.path.join(out_dir, "manifest.json"), "w", encoding="utf-8") as f:
            json.dump(manifest, f, indent=2, sort_keys=True)
            f.write("\n")
    return manifest


def cell_hits(manifest):
    """Hit counts per cell from a manifest (every matrix cell appears)."""
    hits = {}
    for c in manifest["cells"]:
        hits[c["id"]] = 0
    for inp in manifest["inputs"]:
        hits[inp["cell"]] = hits.get(inp["cell"], 0) + 1
    return hits


def selftest():
    cells = matrix_cells()
    ids = [c["id"] for c in cells]
    assert len(ids) == len(set(ids)), "duplicate cell id"
    assert len(PRODUCTIONS) == len(NODE_GENERATORS) + len(DOC_GENERATORS), "generator coverage"
    for pid, rule, cite, kind, ctxs in PRODUCTIONS:
        assert ctxs, "production %s has no contexts" % pid
        assert (pid in NODE_GENERATORS) if kind == "node" else (pid in DOC_GENERATORS), pid
        assert all(c in ALL_NODE_CTXS if kind == "node" else c in ALL_DOC_CTXS for c in ctxs), pid
        assert ctxs == [c for c in (ALL_NODE_CTXS if kind == "node" else ALL_DOC_CTXS) if c in ctxs], pid
    assert len(NODE_GENERATORS) == sum(1 for p in PRODUCTIONS if p[3] == "node")

    with tempfile.TemporaryDirectory(prefix="grammar-selftest-") as td:
        a = os.path.join(td, "a")
        b = os.path.join(td, "b")
        c = os.path.join(td, "c")
        d = os.path.join(td, "d")

        ma = generate(1980, 0, a)
        mb = generate(1980, 0, b)
        # determinism: identical file list, bytes, manifest
        fa = sorted(os.listdir(a))
        fb = sorted(os.listdir(b))
        assert fa == fb, "file lists differ for identical seed"
        for fn in fa:
            with open(os.path.join(a, fn), "rb") as f1, open(os.path.join(b, fn), "rb") as f2:
                assert f1.read() == f2.read(), "bytes differ for identical seed: %s" % fn
        assert json.dumps(ma, sort_keys=True) == json.dumps(mb, sort_keys=True), "manifest differs"

        # coverage: one default run covers every matrix cell once
        hits = cell_hits(ma)
        missing = [cid for cid, n in hits.items() if n != 1]
        assert not missing, "default run does not cover every cell once: %s" % missing
        assert len(ma["inputs"]) == len(cells) == len(set(i["file"] for i in ma["inputs"]))

        # seed sensitivity: another seed moves the corpus. Only the
        # empty-node cells whose document is an absent node with no
        # lexical choice (root, block-seq, explicit-doc, directive-led)
        # are seed-invariant by construction.
        mc = generate(1981, 0, c)
        same = 0
        for inp in ma["inputs"]:
            with open(os.path.join(a, inp["file"]), "rb") as f1, \
                 open(os.path.join(c, inp["file"]), "rb") as f2:
                if f1.read() == f2.read():
                    same += 1
        moved = len(ma["inputs"]) - same
        assert same <= 4, "seed change left %d/%d inputs identical" % (same, len(ma["inputs"]))
        assert all(i["sha256"] == j["sha256"] for i, j in zip(ma["inputs"], mb["inputs"]))
        assert any(i["sha256"] != j["sha256"] for i, j in zip(ma["inputs"], mc["inputs"]))

        # rounds: count = 2x cells hits every cell twice, names stay unique
        md = generate(1980, 2 * len(cells), d)
        hits2 = cell_hits(md)
        assert all(n == 2 for n in hits2.values()), "round coverage wrong"
        assert len(md["inputs"]) == 2 * len(cells)
        assert len(set(i["file"] for i in md["inputs"])) == 2 * len(cells)
        assert os.path.exists(os.path.join(d, "manifest.json"))

    print("gen-grammar-corpus: selftest OK — %d cells (%d productions x contexts), "
          "%d seed-varying, deterministic, seed-sensitive, rounds OK"
          % (len(cells), len(PRODUCTIONS), moved))
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="YAML 1.2 grammar-derived differential corpus generator")
    ap.add_argument("--seed", type=int, default=1980, help="PRNG seed (default 1980)")
    ap.add_argument("--count", type=int, default=0,
                    help="inputs to emit (0 = one per matrix cell)")
    ap.add_argument("--out", help="corpus directory (inputs + manifest.json)")
    ap.add_argument("--selftest", action="store_true", help="prove determinism, seed sensitivity, coverage")
    ap.add_argument("--list-cells", action="store_true", help="print the matrix cells")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()
    if args.list_cells:
        for c in matrix_cells():
            print("%s\t%s\t%s" % (c["id"], c["rule"], c["cite"]))
        return 0
    if not args.out:
        ap.error("--out DIR is required (or use --selftest / --list-cells)")
    manifest = generate(args.seed, args.count, args.out)
    print("gen-grammar-corpus: %d inputs (%d cells, seed %d) in %s"
          % (len(manifest["inputs"]), len(manifest["cells"]), args.seed, args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
