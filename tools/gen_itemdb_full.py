#!/usr/bin/env python3
"""Generate src/itemdb.inc from the FalloutNV VE web port's itemdb.json.

Source: ~/workspace/falloutnvve-web/itemdb.json, the grouped item
database of the web port:

    {group: {KEY: {"type": ..., "name": ...}}}

with the nine groups falloutnv, lonesomeroad, oldworldblues,
honesthearts, deadmoney, tribal, classic, caravan, mercenary (the
Database.cs load order).

Entry order is byte-faithful to the web port: fnv-inventory.js
buildEntries iterates the groups in that order and, within each group,
the keys in JS Object.keys order. JS key order is not plain file order
(canonical integer-like keys sort first), so the entries are dumped
with Node, not parsed here in Python. The raw, un-remapped FormID keys
are used (no load-order prefix remap).

Output: src/itemdb.inc with these static tables in namespace fnv:
  kItemDbFids[]     uint32_t raw FormID per entry
  kItemDbGroups[]   uint8_t group index 0..8 per entry
  kItemDbTypeIdx[]  uint8_t index into kItemDbTypes per entry
  kItemDbNameOffs[] uint32_t offsets into the name pool, same order
  kItemDbTypes[]    distinct record type strings, first-use order
  kItemDbNamePool[] packed NUL terminated names, windows-1252 bytes
  kItemDbCount      number of entries (must be 20314)

Validation (any failure aborts before the output file is touched):
  - every key matches ^[0-9A-Fa-f]{8}$ and reformatting its parsed
    value as %08X reproduces the key uppercased;
  - the total entry count is exactly 20314;
  - every name encodes with Python's cp1252 codec in strict mode (the
    web builder decoded the names from windows-1252, so the pool
    stores those original bytes; a name that does not encode is a
    hard error, never silently altered).
"""

import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
SRC_JSON = os.path.expanduser("~/workspace/falloutnvve-web/itemdb.json")
OUT = os.path.join(REPO, "src", "itemdb.inc")

GROUPS = [
    "falloutnv",
    "lonesomeroad",
    "oldworldblues",
    "honesthearts",
    "deadmoney",
    "tribal",
    "classic",
    "caravan",
    "mercenary",
]
EXPECTED_COUNT = 20314
KEY_RE = re.compile(r"^[0-9A-Fa-f]{8}$")

# Node dump: groups in GROUPS order (passed as JSON on argv), keys in
# Object.keys order within each group. Emits one JSON array of
# [groupIndex, key, type, name] rows on stdout, in entry order.
NODE_DUMP = r"""
'use strict';
const fs = require('fs');
const file = process.argv[1];
const groups = JSON.parse(process.argv[2]);
const db = JSON.parse(fs.readFileSync(file, 'utf8'));
const top = Object.keys(db);
const missing = groups.filter(g => !Object.prototype.hasOwnProperty.call(db, g));
const extra = top.filter(g => !groups.includes(g));
if (missing.length || extra.length) {
  console.error('group mismatch: missing=' + JSON.stringify(missing) +
                ' extra=' + JSON.stringify(extra));
  process.exit(1);
}
const rows = [];
groups.forEach((g, gi) => {
  const group = db[g];
  for (const key of Object.keys(group)) {
    const e = group[key];
    rows.push([gi, key, e.type, e.name]);
  }
});
process.stdout.write(JSON.stringify(rows));
"""


def fail(msg):
    sys.stderr.write("gen_itemdb_full: error: %s\n" % msg)
    return 1


def c_escape(text):
    # Identical to tools/gen_itemdb.py: escape per windows-1252 byte,
    # not per character: several cp1252 punctuation characters decode
    # to code points above 0xFF (for example U+20AC), and escaping the
    # code point would emit extra bytes. The pool stores the original
    # cp1252 bytes.
    out = []
    for o in text.encode("cp1252"):
        if o == 0x22:
            out.append('\\"')
        elif o == 0x5C:
            out.append("\\\\")
        elif 0x20 <= o < 0x7F:
            out.append(chr(o))
        else:
            out.append("\\%03o" % o)
    return "".join(out)


def dump_entries():
    """Return the ordered [groupIndex, key, type, name] rows via Node."""
    try:
        proc = subprocess.run(
            ["node", "-e", NODE_DUMP, SRC_JSON, json.dumps(GROUPS)],
            capture_output=True, text=True)
    except FileNotFoundError:
        raise RuntimeError("node not found on PATH; the entry dump "
                           "requires Node for true JS Object.keys order")
    if proc.returncode != 0:
        raise RuntimeError("node dump failed: %s" % proc.stderr.strip())
    return json.loads(proc.stdout)


def main():
    if not os.path.isfile(SRC_JSON):
        return fail("itemdb.json not found at %s" % SRC_JSON)

    try:
        rows = dump_entries()
    except RuntimeError as exc:
        return fail(str(exc))

    # ---- validation: fail loudly, write nothing on any violation ----
    errors = []
    if len(rows) != EXPECTED_COUNT:
        errors.append("entry count is %d, expected %d"
                      % (len(rows), EXPECTED_COUNT))
    for gi, key, typ, name in rows:
        if not isinstance(key, str) or not KEY_RE.match(key):
            errors.append("group %s: key %r does not match ^[0-9A-Fa-f]{8}$"
                          % (GROUPS[gi], key))
            continue
        if "%08X" % int(key, 16) != key.upper():
            errors.append("group %s: key %r reformats to %08X"
                          % (GROUPS[gi], key, int(key, 16)))
        if not isinstance(typ, str) or not typ:
            errors.append("group %s key %s: missing/empty type %r"
                          % (GROUPS[gi], key, typ))
        if not isinstance(name, str):
            errors.append("group %s key %s: name is not a string: %r"
                          % (GROUPS[gi], key, name))
            continue
        try:
            name.encode("cp1252")  # strict: the pool stores these bytes
        except UnicodeEncodeError as exc:
            errors.append("group %s key %s: name %r does not encode as "
                          "cp1252 (%s)" % (GROUPS[gi], key, name, exc))
        try:
            if isinstance(typ, str):
                typ.encode("cp1252")
        except UnicodeEncodeError as exc:
            errors.append("group %s key %s: type %r does not encode as "
                          "cp1252 (%s)" % (GROUPS[gi], key, typ, exc))
    if errors:
        for msg in errors[:50]:
            sys.stderr.write("gen_itemdb_full: error: %s\n" % msg)
        if len(errors) > 50:
            sys.stderr.write("gen_itemdb_full: ... and %d more errors\n"
                             % (len(errors) - 50))
        return 1

    # ---- build the tables ----
    fids = []
    group_idx = []
    type_idx = []
    offsets = []
    types = []
    type_to_idx = {}
    pool_parts = []
    pos = 0
    for gi, key, typ, name in rows:
        fids.append(int(key, 16))
        group_idx.append(gi)
        if typ not in type_to_idx:
            type_to_idx[typ] = len(types)
            types.append(typ)
        type_idx.append(type_to_idx[typ])
        offsets.append(pos)
        pool_parts.append(name)
        pos += len(name.encode("cp1252")) + 1
    pool_size = pos

    # ---- write ----
    with open(OUT, "w", encoding="ascii", newline="\n") as out:
        out.write("// itemdb.inc: generated by tools/gen_itemdb_full.py from the\n")
        out.write("// FalloutNV VE web port's itemdb.json (all nine item database files,\n")
        out.write("// in Database.cs load order). Do not edit by hand; regenerate with\n")
        out.write("// the script.\n")
        out.write("#pragma once\n\n")
        out.write("namespace fnv {\n\n")
        out.write("// One row per database entry, in the web buildEntries order: groups\n")
        out.write("// in the order falloutnv, lonesomeroad, oldworldblues, honesthearts,\n")
        out.write("// deadmoney, tribal, classic, caravan, mercenary; keys in stored\n")
        out.write("// order within each group.\n")
        out.write("static const uint32_t kItemDbFids[] = {\n")
        for i in range(0, len(fids), 8):
            chunk = ", ".join("0x%08Xu" % f for f in fids[i:i + 8])
            out.write("    %s,\n" % chunk)
        out.write("};\n\n")
        out.write("static const uint8_t kItemDbGroups[] = {\n")
        for i in range(0, len(group_idx), 16):
            chunk = ", ".join("%d" % g for g in group_idx[i:i + 16])
            out.write("    %s,\n" % chunk)
        out.write("};\n\n")
        out.write("static const uint8_t kItemDbTypeIdx[] = {\n")
        for i in range(0, len(type_idx), 16):
            chunk = ", ".join("%d" % t for t in type_idx[i:i + 16])
            out.write("    %s,\n" % chunk)
        out.write("};\n\n")
        out.write("static const uint32_t kItemDbNameOffs[] = {\n")
        for i in range(0, len(offsets), 8):
            chunk = ", ".join("%du" % o for o in offsets[i:i + 8])
            out.write("    %s,\n" % chunk)
        out.write("};\n\n")
        out.write("static const char* const kItemDbTypes[] = {\n")
        for i in range(0, len(types), 8):
            chunk = ", ".join('"%s"' % c_escape(t) for t in types[i:i + 8])
            out.write("    %s,\n" % chunk)
        out.write("};\n\n")
        out.write("static const char kItemDbNamePool[] =\n")
        for name in pool_parts:
            out.write('    "%s\\0"\n' % c_escape(name))
        out.write("    ;\n\n")
        out.write("static const size_t kItemDbCount = %d;\n\n" % len(fids))
        out.write("}  // namespace fnv\n")

    print("wrote %s: %d entries, %d types, name pool %d bytes from %s"
          % (OUT, len(fids), len(types), pool_size, SRC_JSON))
    return 0


if __name__ == "__main__":
    sys.exit(main())
