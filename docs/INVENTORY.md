# FNV-NX Save Editor NRO: Inventory Feasibility Assessment

Scope: read-only analysis of the C# FalloutNV VE sources in
`~/workspace/falloutnvve-raw/Fallout3VE/`, cross-checked against the parallel
web assessment in `/tmp/webve-spec/inventory-feasibility.md` and against the
real fixture `~/workspace/user/files/Savegame_0_76wu.dat` (1,802,529 bytes,
header `FO3SAVEGAME`, a raw save). The fixture was parsed with a small
read-only Python re-implementation of the C# offset scan, FormID table build,
and inventory tokenizer. Nothing in the fixture was modified.

## 1. Verdict: PORT WITH LIMITS

Quantity editing, bottle caps included, ports cleanly to a self-contained
C++ NRO with no external data files, and it is verified end to end on the
fixture: the full C# parse chain (OffsetsClass, FormIDTable, ItemsClass)
locates the bottle caps record at absolute file offset 447636, FormID
0x0000000F, current quantity 9,999,999, and the quantity write is a 4-byte
little-endian in-place overwrite at offset + 5 that cannot change the file
size or shift any other byte. The limits are around the edges, not in the
core: (a) item names are not needed for quantity editing and should ship
only if the trimmed name table is embedded (about 428 KB uncompressed,
about 153 KB compressed, see section 4), otherwise the UI shows FormID and
quantity only; (b) condition editing ports too but only for records that
carry a condition marker (2 of the 25 fixture records do, caps does not);
(c) the C# FormID swap (`update_item_fid`) should be left out, because it
does not edit the selected record at all, it rewrites the first matching
FormID table entry and silently changes every item that shares that FormID.

## 2. Exact parse algorithm

### 2.1 Locating the inventory slice (Offsets.cs, Savegame.cs)

Nothing is at a fixed offset. `OffsetsClass` finds everything by byte
search, then `Savegame.break_down()` slices:

```
header_pat   = 7C 0D 00 7C "FalloutNV.esm" 7C        // byte search, first hit
addon_count  = byte at (header_pat_offset - 1)
p            = header_pat_offset
advance p past ((addon_count * 2) + 1) bytes equal to 0x7C
formid_size  = int32_le at p        // misleading name: this VALUE is the
                                    // file offset of the FormID table
identifiers  = int32_le at formid_size
formid_start = formid_size + 4
formid_end   = formid_start + identifiers * 4
fid_table    = FormID table built in 2.2

pip_index    = first index i with fid_table[i] == 0x00015038   // Pip-Boy
               (OffsetsClass.fid_array() asks the user a Yes/No dialog and
                uses 0x0011BACB, the Pimp-Boy, if they answer Yes; an NRO
                port should try Pip-Boy first, then Pimp-Boy, no dialog)
pinv_end     = LAST occurrence of pattern  7C <pip_index as 3 bytes BE> 7C
pinv_start   = last occurrence of 7C 00 00 80 3F at or before pinv_end
pinv_fitem   = first x >= pinv_start with
               data[x]==0x7C and data[x+4]==0x7C and data[x+9]==0x7C
pinv_eitem   = (first occurrence of 7C 00 00 00 7C at or after pinv_fitem)
               - 0x15
inventory    = data[pinv_fitem .. pinv_eitem)     // Savegame.break_down()
```

`Fallout3VE.load_items()` then constructs
`ItemsClass(savegame_pinventory, offsets.inventory_fitem, lookup_table)`,
so every item offset reported later is absolute:
`item_offset = pinv_fitem + token_offset_within_slice`.

Fixture values, for the harness to assert against: header pattern at
442538, addon_count 4, FormID table offset 1772420, identifiers 7522,
Pip-Boy index 209 (no Pimp-Boy entry present), pinv_end 447689,
pinv_start 447542, pinv_fitem 447581, pinv_eitem 447902, inventory slice
321 bytes, 25 item records parsed.

### 2.2 FormID table (FormID.cs)

```
identifiers = int32_le(fid_slice, 0)
for x in [0, identifiers):
    table[x] = int32_le(fid_slice, x * 4)
```

Quirk that must be replicated, not cleaned up: the slice starts at the
count word itself, so `table[0]` is the identifier count (7522 in the
fixture), every real entry sits one slot later than a clean reading would
put it, and the last real entry in the slice is never read. `ItemsClass`
indexes this table with the item SID and rejects `sid == 0` and
`sid >= table.Length`, then sets `item.fid = table[sid]`. Building the
table any other way changes which FormID every item resolves to. The
fixture proves the quirky version is the right one: with it, SID 6464
resolves to 0x0000000F (caps) and SID 209 resolves to 0x00015038
(Pip-Boy), both correct.

### 2.3 Item records (Items.cs)

Records have no length field. `tokenize_items()` splits the inventory
slice at every position `x` where:

```
data[x] == 0x7C and data[x+1] != 0x7C and data[x+2] != 0x7C
and data[x+3] != 0x7C and data[x+4] == 0x7C
```

Consecutive token positions delimit one record; the final token is the
slice length. Records of length 9 or less are skipped. There is no count
field and no terminator record inside the slice: the list ends because
the slice itself ends at `pinv_eitem` (section 2.1). `parse_item(record)`:

```
offset  size  field
0       1     0x7C delimiter
1       3     SID, index into the FormID table, BIG-endian
              (Conv.ToInt32(bytes, true), the XLib swap flag; confirmed
               by the fixture, see below)
4       1     0x7C delimiter
5       4     quantity, int32 little-endian, BUT only if none of bytes
              5..8 equals 0x7C; if any does, quantity is the sentinel -1
              (non-stackable, the C# UI disables the quantity box)
9       1     0x7C delimiter (implied by the pinv_fitem probe)
10      var   extra data, opaque except for the condition scan
```

Condition scan, only when the record is longer than 15 bytes: scan from
byte 10 for the byte pair `7C 25` ("|%") with at least 5 bytes remaining
in the record; the 4 bytes at `marker + 3` are a little-endian float,
truncated to int for display. No marker means condition is the sentinel
-1 and the C# UI disables the condition box.

Endianness note: XLib is a binary-only dependency, so its swap flags are
inferred from the call sites. The fixture settles them. Reading the SID
as big-endian and the quantity as little-endian produces a fully coherent
inventory (Pip-Boy resolves to itself, caps resolve to 0x0000000F,
quantities are 1, 2, 7, 12 and 9,999,999, two condition floats decode to
sane values near 9999 and exactly 29.0). Any other combination produces
garbage FormIDs. This agrees with the web assessment, which flagged the
same inference as needing fixture confirmation; it is now confirmed.

## 3. Exact writes

### Quantity (Fallout3VE.cs, verified byte for byte)

```csharp
public bool update_item_qty(int item_offset, int qty)
{
    savegame.savegame_update(item_offset + 0x5, BitConverter.GetBytes(qty));
    return true;
}
```

That is: 4 bytes, little-endian signed int32, written at
`item_offset + 5`, where `item_offset` is the absolute file offset of the
record (its leading 0x7C). In place, same size, no shifting.
`savegame_update()` bounds-checks `offset + length` against the file size
and re-runs `break_down()` after writing. A port must add one guard the
C# relies on the UI for: refuse to write when the parsed quantity is the
-1 sentinel, because bytes 5..8 of such a record are not a quantity and
overwriting them corrupts the record's extra data.

### Condition

`update_item_cdn(item_offset, cdn)` converts the integer the user typed
to a float (`Conv.GetBytes((float)cdn, false)`, 4-byte little-endian
float) and calls `Savegame.savegame_cdnupdate(item_offset, bytes)`,
which scans forward from `item_offset` for the THREE byte pattern
`7C 25 7C` (the write side requires the trailing 0x7C; the read side
only required `7C 25`) and writes the 4 float bytes at `marker + 3`.
No marker found is a silent no-op that still returns true. Condition is
therefore not at a fixed record offset; it is marker-relative. Caps has
no marker (its record is 11 bytes), so condition editing does not apply
to caps.

### FormID swap: leave out

`update_item_fid(current_fid, new_fid)` calls
`Savegame.savegame_fidupdate()`, which searches the whole save starting
at the FormID table offset for the first occurrence of the current
FormID's 4 little-endian bytes and overwrites them with the new FormID.
It edits the table, not the inventory record, so it retargets every item
sharing that FormID, and the first byte-pattern match wins whether or
not it is the intended table slot. Out of scope for a quantity editor.

## 4. Data requirements

Where the names come from, exactly: external tab-separated text files,
not an embedded resource, not the repo's `Csv/` folder (that folder is
the source of the LumenWorks CSV parser library), and not `Resources/`
(icons, GPL text and KV.bin only). `Database.cs` loads, in both
constructors, from `Application.StartupPath + "\itemdb\<name>.db"` with a
tab-delimited `CsvReader` with no header row. The files live in the repo
at `Fallout3VE/bin/Debug/itemdb/` and identically in
`bin/Release/itemdb/`. Measured on disk:

```
file              bytes    lines
falloutnv.db      796072   15237
deadmoney.db       82818    1402
oldworldblues.db   82572    1365
lonesomeroad.db    73274    1236
honesthearts.db    61510    1058
classic.db           373       6
caravan.db           186       3
mercenary.db         187       3
tribal.db            169       3
total            1097161   20313
```

Of the 5 columns, the code uses 3: column 0 is the FormID as 8-character
uppercase hex (the lookup key, matched by substring `Contains` against
`fid.ToString("X8")`, first match wins, fallback name "UNKNOWN" and type
"UK"), column 2 is the 4-character record type, column 4 is the display
name. Column 1 (editor ID) and column 3 (a space) are ignored.
`LTIndex.i_cdn` is never populated, so `get_cdn()` always returns "N/A":
there is no per-item condition data to port. One fidelity detail: the
constructor used in practice remaps DLC FormIDs by replacing every
occurrence of "01" in the FormID string with "0" plus the DLC ESM's
load-order index, for Dead Money, Honest Hearts, Old World Blues and
Lonesome Road only. Without the remap, DLC items still parse and their
quantities stay editable; only their names resolve to UNKNOWN.

What an NRO port needs:

- For quantity and condition editing: nothing. Zero data files, zero
  embedded tables. The parse needs only the save bytes and the FormID
  table inside the save itself.
- For names and types in the UI: either ship without them (list rows as
  `0x0000000F  qty 9999999`, perfectly usable, and caps can even be
  pinned as a hardcoded first row since its FormID is known), or embed a
  trimmed table built from the 9 files keeping only columns 0, 2 and 4.
  Measured sizes for that trimmed table: about 428 KB as a binary blob
  (4-byte FormID + 1-byte type index + null-terminated name, 51 distinct
  types), about 153 KB gzip/zlib compressed, versus 1,097,161 bytes for
  the raw files (about 282 KB gzipped whole). The built NRO is currently
  about 276 KB, so even the uncompressed embed keeps it well under
  1 MB with no external files. The files are not clean UTF-8, so decode
  as windows-1252 when building the table. Verdict on this point: names
  are an optional embed, never a blocker.

## 5. Fixture result and verification plan

Fixture result (the question asked): yes, the caps item is locatable in
this fixture through the parsed FormID table, with no guessing.

```
caps record absolute offset   447636
record bytes                  7C 00 19 40 7C 7F 96 98 00 7C 00
SID (bytes 1..3, big-endian)  6464
fid_table[6464]               0x0000000F  (bottle caps)
quantity (bytes 5..8, LE)     0x0098967F = 9,999,999
condition                     none (sentinel -1, 11-byte record)
quantity write target         bytes 447641..447644 (offset + 5, 4 bytes)
```

The 9,999,999 value is plausible but notable: four other fixture records
also sit at 9,999,999, so this save looks already edited. That does not
weaken it as a test fixture; it strengthens the diff test below, because
the harness changes the value to something distinctive.

Host harness plan (runs on PC against the fixture, before any NRO work):

1. Copy the fixture to a scratch file. Never write to the original.
2. Parse with the section 2 algorithm. Assert the section 2.1 fixture
   values (FormID table at 1772420, 7522 identifiers, pinv_fitem
   447581, pinv_eitem 447902) and that exactly 25 records parse.
3. Assert the caps record: SID 6464, FormID 0x0000000F, quantity
   9,999,999, at absolute offset 447636.
4. Edit: write int32 little-endian 12345 at 447636 + 5.
5. Reload the edited copy from scratch and re-parse. Assert caps now
   reads 12345, and assert the other 24 records are byte-identical in
   SID, FormID, quantity and condition to the first parse.
6. Diff the edited copy against the original fixture byte by byte.
   Assert the diff is confined to exactly the 4 bytes at
   447641..447644, and that the file size is unchanged at 1,802,529.
7. Negative tests: assert the writer refuses a record whose parsed
   quantity is -1, refuses a SID of 0 or out of table range, and that a
   truncated or non-FO3SAVEGAME input fails the load instead of parsing
   partially.
8. Condition spot check on the same fixture: record at 447658 carries a
   condition marker (decoded value truncates to 9999) and the record at
   447844 carries one decoding to exactly 29.0. If condition editing is
   included, repeat steps 4 to 6 on the 447844 record, writing float
   50.0 at its marker + 3, and assert the diff is confined to those
   4 bytes.

In-game confirmation (a load test of the edited save in FNV-NX showing
12345 caps) remains a hardware step for the user; the harness proves the
byte-level contract, which is all the C# editor itself guarantees.

## 6. Risks specific to inventory

- Variable-length records with no length field. Record boundaries come
  only from the 0x7C frame pattern. Extra data can contain 0x7C bytes
  (the fixture's last record, 27 bytes at 447875, contains several), so
  a tokenizer that diverges from the C# pattern by even one condition
  splits or merges records and every later offset shifts. Mitigation:
  replicate `tokenize_items()` exactly, including its skip-ahead by 4
  after a match, and assert the fixture record count of 25.
- The quantity sentinel. If any of bytes 5..8 is 0x7C the field is not a
  quantity. Writing there anyway is the single easiest way to corrupt a
  record. Gate writes on quantity != -1 (section 3).
- Heuristic slice boundaries. `pinv_eitem` is the first
  `7C 00 00 00 7C` after the first item, minus an unexplained 0x15, and
  `pinv_end` anchors on the Pip-Boy record, which in the fixture is
  itself one of the parsed records (at 447689, quantity 0). A save with
  an unusual inventory tail could make the slice too short or too long.
  The parser tolerates this because records are self-framing, but the
  harness should treat a record count or slice length that differs
  wildly from expectations as a stop, not a partial success.
- The FormID table off-by-one (section 2.2). "Fixing" it silently
  renames every item. Replicate the C# indexing verbatim.
- Unknown and out-of-range SIDs. `process_inventory()` checks
  `sid < lookup_table.Length` before indexing; the unused
  `parse_chunk()` variant does not. A port must keep the bounds check,
  skip `sid == 0`, and display unknown FormIDs as their hex value rather
  than dropping the record, because a dropped record in the UI invites
  the user to edit the wrong row.
- Condition marker ambiguity. The read scan accepts `7C 25` anywhere
  from byte 10; the write scan requires `7C 25 7C`. A record whose extra
  data contains an early `7C 25` not followed by 0x7C would display a
  condition read from one place and write it to another. Gate condition
  editing on the write-side pattern existing, and verify with the
  section 5 spot check.
- Pimp-Boy saves. If the player uses the Pimp-Boy (FormID 0x0011BACB),
  the Pip-Boy anchor is absent and `pinv_end` resolution fails or
  anchors wrong. The C# asks the user; the port should try Pip-Boy,
  then Pimp-Boy, then refuse to open the inventory tab (other tabs
  unaffected). The fixture has no Pimp-Boy entry, so this path is
  untested by the fixture and should be labelled as such.
- DLC load-order remap (section 4) affects names only, never offsets or
  quantities. Do not let a name lookup failure block an edit.

## Cross-check against the web assessment

The web assessment's facts agree with the C# source on every point
checked: the offset chain, the FormID table quirk, the record layout,
the quantity write at offset + 5, the condition marker write, the
FormID swap semantics, and the database location, format and total size
(1,097,161 bytes, 20,313 entries). Two disagreements, both of framing
rather than fact:

1. Its verdict, "full inventory editing is portable", is scoped to a web
   page that can `fetch()` the 9 database files as static assets. That
   route does not exist for a self-contained NRO with no external data
   files. The NRO equivalent is the trimmed embed measured in section 4
   (about 428 KB raw, about 153 KB compressed), or no names at all.
   Hence PORT WITH LIMITS here instead of an unqualified port.
2. It lists the SID and condition-float endianness as inferred and
   unverified against a fixture. The fixture parse in section 2.3 now
   verifies both: big-endian SID and little-endian quantity and float
   produce a coherent 25-record inventory with correct caps and Pip-Boy
   resolution. That caveat can be retired.
