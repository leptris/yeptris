#!/usr/bin/env python3
"""gen-idna-props.py — generate src/yeptris/validate/idna_props.inc.

The IDNA 2008 (RFC 5892) derived property table and the companion
Unicode facts the validate/format.c idn-hostname checker reads:

  - the derived property per code point (the RFC 5892 section 3
    algorithm over Unicode 13.0.0: Python unicodedata for the general
    categories, the Unstable NFKC check and the bidi classes; the UCD's
    DerivedCoreProperties.txt for Default_Ignorable_Code_Point; the
    Hangul_Syllable_Type of the conjoining Jamo from the known ranges);
  - the Script property ranges for Greek, Hebrew, Hiragana, Katakana,
    Han (Scripts.txt) — the RFC 5892 Appendix A contextual rules;
  - the canonical combining class 9 (Virama) ranges;
  - the Joining_Type L/D/R/T ranges (ArabicShaping.txt) — the ZWNJ
    context.

Usage:
  python3 scripts/gen-idna-props.py UCD_DIR > src/yeptris/validate/idna_props.inc

UCD_DIR holds DerivedCoreProperties.txt, Scripts.txt and
ArabicShaping.txt from https://www.unicode.org/Public/13.0.0/ucd/.
"""

import sys
import unicodedata


def read_ucd(path):
    out = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            out.append(line)
    return out


def parse_points(fields):
    rng = fields.strip()
    if ".." in rng:
        lo, hi = rng.split("..")
        return int(lo, 16), int(hi, 16)
    v = int(rng, 16)
    return v, v


def ranges_from_points(points):
    """Sorted inclusive (lo, hi) ranges from a set of code points."""
    out = []
    for cp in sorted(points):
        if out and cp == out[-1][1] + 1:
            out[-1][1] = cp
        else:
            out.append([cp, cp])
    return [(a, b) for a, b in out]


def emit_ranges(name, ranges):
    lines = ["static const uint32_t %s[] = {" % name]
    flat = []
    for a, b in ranges:
        flat.append(a)
        flat.append(b)
    for i in range(0, len(flat), 10):
        chunk = flat[i : i + 10]
        lines.append("    " + ", ".join("0x%04X" % v for v in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


def emit_triples(name, triples):
    lines = ["static const uint32_t %s[] = {" % name]
    flat = []
    for a, b, c in triples:
        flat.extend([a, b, c])
    for i in range(0, len(flat), 9):
        chunk = flat[i : i + 9]
        lines.append("    " + ", ".join("0x%04X" % v for v in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


BIDI_CODES = {
    "L": 0,
    "R": 1,
    "AL": 2,
    "AN": 3,
    "EN": 4,
    "NSM": 5,
    "ES": 6,
    "CS": 7,
    "ET": 8,
    "ON": 9,
    "BN": 10,
}

# RFC 5892 section 2.6 Exceptions.
EXCEPTIONS = {
    0x00DF: "PVALID",
    0x03C2: "PVALID",
    0x06FD: "PVALID",
    0x06FE: "PVALID",
    0x0F0B: "PVALID",
    0x3007: "PVALID",
    0x00B7: "CONTEXTO",
    0x0375: "CONTEXTO",
    0x05F3: "CONTEXTO",
    0x05F4: "CONTEXTO",
    0x30FB: "CONTEXTO",
    0x0640: "DISALLOWED",
    0x07FA: "DISALLOWED",
    0x302E: "DISALLOWED",
    0x302F: "DISALLOWED",
    0x3031: "DISALLOWED",
    0x3032: "DISALLOWED",
    0x3033: "DISALLOWED",
    0x3034: "DISALLOWED",
    0x3035: "DISALLOWED",
    0x303B: "DISALLOWED",
}
for cp in range(0x0660, 0x066A):
    EXCEPTIONS[cp] = "CONTEXTO"
for cp in range(0x06F0, 0x06FA):
    EXCEPTIONS[cp] = "CONTEXTO"
EXCEPTIONS[0x200C] = "CONTEXTJ"
EXCEPTIONS[0x200D] = "CONTEXTJ"

# RFC 5892 section 2.9 OldHangulJamo: Hangul_Syllable_Type L, V, T.
OLD_HANGUL_JAMO = [
    (0x1100, 0x11FF),
    (0xA960, 0xA97F),
    (0xD7B0, 0xD7FF),
    (0x3130, 0x318F),
]

# RFC 5892 section 2.5 IgnorableBlocks.
IGNORABLE_BLOCKS = [
    (0x034F, 0x034F),
    (0x115F, 0x1160),
    (0x17B4, 0x17B5),
    (0x2065, 0x2065),
    (0x3164, 0x3164),
    (0xFFA0, 0xFFA0),
    (0xE0001, 0xE0001),
    (0xE0020, 0xE007F),
]

LETTER_DIGITS = {"Ll", "Lu", "Lo", "Nd", "Lm", "Mn", "Mc"}
MARK_CATS = {"Mn", "Mc", "Me"}


def in_ranges(ranges, cp):
    for lo, hi in ranges:
        if lo <= cp <= hi:
            return True
        if cp < lo:
            return False
    return False


def main():
    if len(sys.argv) != 2:
        sys.stderr.write(__doc__)
        return 2
    ucd = sys.argv[1]
    default_ignorable = []
    for line in read_ucd(ucd + "/DerivedCoreProperties.txt"):
        parts = [p.strip() for p in line.split(";")]
        if len(parts) >= 2 and parts[1] == "Default_Ignorable_Code_Point":
            lo, hi = parse_points(parts[0])
            default_ignorable.append((lo, hi))

    scripts = {"Greek": [], "Hebrew": [], "Hiragana": [], "Katakana": [], "Han": []}
    for line in read_ucd(ucd + "/Scripts.txt"):
        parts = [p.strip() for p in line.split(";")]
        if len(parts) >= 2 and parts[1] in scripts:
            lo, hi = parse_points(parts[0])
            scripts[parts[1]].append((lo, hi))

    join = {"L": [], "D": [], "R": [], "T": []}
    for line in read_ucd(ucd + "/ArabicShaping.txt"):
        parts = [p.strip() for p in line.split(";")]
        if len(parts) >= 3 and parts[2] in join:
            cp = int(parts[0], 16)
            join[parts[2]].append((cp, cp))

    def is_noncharacter(cp):
        return 0xFDD0 <= cp <= 0xFDEF or (cp & 0xFFFF) in (0xFFFE, 0xFFFF)

    def is_whitespace(cp):
        return cp in (0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x85) or unicodedata.category(chr(cp)) in (
            "Zs",
            "Zl",
            "Zp",
        )

    def derived(cp):
        """RFC 5892 section 3."""
        if cp in EXCEPTIONS:
            return EXCEPTIONS[cp]
        cat = unicodedata.category(chr(cp))
        if cat == "Cn" and not is_noncharacter(cp):
            return "UNASSIGNED"
        if (0x61 <= cp <= 0x7A) or (0x30 <= cp <= 0x39) or cp == 0x2D:
            return "PVALID"
        if cp in (0x200C, 0x200D):
            return "CONTEXTJ"
        ch = chr(cp)
        if unicodedata.normalize("NFKC", ch) != ch:
            return "DISALLOWED"  # Unstable
        if in_ranges(default_ignorable, cp) or is_whitespace(cp) or is_noncharacter(cp):
            return "DISALLOWED"  # IgnorableProperties
        if in_ranges(IGNORABLE_BLOCKS, cp):
            return "DISALLOWED"
        if in_ranges(OLD_HANGUL_JAMO, cp):
            return "DISALLOWED"
        if cat in LETTER_DIGITS:
            return "PVALID"
        return "DISALLOWED"

    pvalid = []
    context = []
    bidi_ne = []
    marks = []
    virama = []
    for cp in range(0x110000):
        if 0xD800 <= cp <= 0xDFFF:
            continue
        prop = derived(cp)
        if prop == "PVALID":
            pvalid.append(cp)
        if prop in ("PVALID", "CONTEXTO", "CONTEXTJ"):
            context.append(cp)
            bc = unicodedata.bidirectional(chr(cp))
            code = BIDI_CODES.get(bc, 0)
            if code != 0:
                bidi_ne.append((cp, code))
        if unicodedata.category(chr(cp)) in MARK_CATS:
            marks.append(cp)
        if unicodedata.combining(chr(cp)) == 9:
            virama.append(cp)

    def ranges_of_points(points):
        return ranges_from_points(set(points))

    bidi_triples = []
    for cp, code in bidi_ne:
        if bidi_triples and cp == bidi_triples[-1][1] + 1 and code == bidi_triples[-1][2]:
            bidi_triples[-1][1] = cp
        else:
            bidi_triples.append([cp, cp, code])

    join_triples = []
    for name, code in (("L", 1), ("D", 2), ("R", 3), ("T", 4)):
        for lo, hi in join[name]:
            join_triples.append((lo, hi, code))
    join_triples.sort()

    out = []
    out.append(
        "/* idna_props.inc — generated by scripts/gen-idna-props.py from Unicode\n"
        " * 13.0.0 (Python unicodedata + UCD DerivedCoreProperties.txt,\n"
        " * Scripts.txt, ArabicShaping.txt) and the RFC 5892 section 3 derived\n"
        " * property algorithm. Sorted inclusive (lo, hi) scalar ranges /\n"
        " * (lo, hi, class) triples. Do not edit. */\n"
    )
    out.append(emit_ranges("IDNA_PVALID", ranges_of_points(pvalid)))
    out.append("")
    out.append(emit_ranges("IDNA_MARK", ranges_of_points(marks)))
    out.append("")
    out.append(emit_ranges("IDNA_VIRAMA", ranges_of_points(virama)))
    out.append("")
    out.append(emit_triples("IDNA_BIDI", bidi_triples))
    out.append("")
    out.append(emit_triples("IDNA_JOIN", join_triples))
    out.append("")
    for name in ("Greek", "Hebrew", "Hiragana", "Katakana", "Han"):
        out.append(emit_ranges("IDNA_SCRIPT_" + name.upper(), scripts[name]))
        out.append("")
    sys.stdout.write("\n".join(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
