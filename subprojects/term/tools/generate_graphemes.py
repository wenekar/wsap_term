#!/usr/bin/env python3
"""Generate the terminal's private Unicode grapheme boundary table."""

import argparse
import re
from pathlib import Path

from generate_unicode import header_version

# Two bits of the per-code-point byte are reserved for terminal width.
BREAKS = ["Other", "Control", "CR", "LF", "Extend", "ZWJ", "SpacingMark",
          "Prepend", "L", "V", "T", "LV", "LVT", "Regional_Indicator"]
CONJUNCTS = ["None", "Extend", "Linker", "Consonant"]


def properties(path, field):
    """Yield inclusive ranges and property names from the selected UCD field."""
    for raw in path.read_text(encoding="utf-8").splitlines():
        fields = raw.split("#", 1)[0].strip().split(";")
        if len(fields) < 2 or field and fields[1].strip() != field:
            continue
        bounds = fields[0].strip().split("..")
        yield int(bounds[0], 16), int(bounds[-1], 16), fields[-1].strip()


def generate(breaks, derived):
    """Pack the first eight bits of each change point with the two boundary properties."""
    version = header_version(breaks)
    if header_version(derived) != version:
        raise ValueError("GraphemeBreakProperty and DerivedCoreProperties versions differ")
    values = bytearray(0x110000)
    for lo, hi, name in properties(breaks, None):
        # Hangul syllables alternate LV and LVT in groups of 28.
        if name in ("LV", "LVT"):
            if not 0xAC00 <= lo <= hi <= 0xD7A3:
                raise ValueError("Unexpected precomposed Hangul syllable")
            continue
        values[lo:hi + 1] = bytes([BREAKS.index(name)]) * (hi + 1 - lo)
    for lo, hi, name in properties(derived, "InCB"):
        value = CONJUNCTS.index(name) << 4
        for cp in range(lo, hi + 1):
            values[cp] |= value

    out = [f"/* Generated from Unicode {version} by tools/generate_graphemes.py. */",
           "enum {"]
    for index, name in enumerate(BREAKS):
        out.append(f"    GCB_{name.upper()} = {index},")
    for index, name in enumerate(CONJUNCTS):
        out.append(f"    INCB_{name.upper()} = {index << 4},")
    out.extend(["};", "", "/* Each entry stores (first code point << 8) | InCB | GCB. */",
                "static const uint32_t grapheme_breaks[] = {"])
    changes = [cp << 8 | value for cp, value in enumerate(values)
               if cp == 0 or value != values[cp - 1]]
    for i in range(0, len(changes), 8):
        out.append("    " + ", ".join(f"0x{v:08X}" for v in changes[i:i + 8]) + ",")
    return "\n".join(out + ["};", ""])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("grapheme_break_property", type=Path)
    parser.add_argument("derived_core_properties", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    width = Path(__file__).resolve().parents[1] / "include/wsap_vtcore/unicode/unicode_data.inc"
    version = header_version(args.grapheme_break_property)
    if not re.search(rf'^#define WSAP_VTCORE_UNICODE_DATA_VERSION "{re.escape(version)}"$',
                     width.read_text(encoding="utf-8"), re.MULTILINE):
        parser.error("The boundary and width tables must use the same Unicode version")
    args.output.write_text(generate(args.grapheme_break_property, args.derived_core_properties),
                           encoding="utf-8")


if __name__ == "__main__":
    main()
