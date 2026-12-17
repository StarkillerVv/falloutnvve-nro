# FNV-NX Save Editor NRO: C++ Porting Spec for the FalloutNV VE Raw-Mode Save Parser

Status: definitive. Source of truth is the verified C# fork at
`~/workspace/falloutnvve-raw/Fallout3VE/` (`Offsets.cs`, `Savegame.cs`,
`Fallout3VE.cs`, `MiscFunctions.cs`), cross-checked against the verified
harness output at `/tmp/harness/output.txt` and the parallel web-port specs
in `/tmp/webve-spec/`. Where a web spec and the C# disagree, the C# (and,
for XLib behaviour, the empirically verified XLib results recorded in
`/tmp/webve-spec/conv-spec.md`) wins; every disagreement is listed in
section 9.

Scope of the port: raw mode only. The input is a raw `savegame.dat` whose
bytes are the save data directly. There is no STFS container step, no
rehash/resign step, and no padding added on save. All offsets in this spec
are absolute, 0-based byte indices into that buffer. All offsets in C# are
signed 32-bit `int`; use `int32_t` (or `int`) in C++ and keep signed
arithmetic, because several failure checks below depend on negative
intermediate values being detectable.

Conventions used in the tables:

- `data` is the whole save buffer, `data.size()` its length `H`.
- `0x7C` is the byte value of the ASCII character `|` (pipe). It is the
  field delimiter throughout the header and the anchor patterns.
- "LE" means little-endian, "BE" means big-endian.
- `BytePeice(data, start, len)` is the XLib slice helper defined in
  section 3.1. The spelling "Peice" is the real XLib member name.

Premise correction, recorded once: the task brief described
`MiscFunctions.cs` as holding the ByteFunctions helpers used by the
scanner. It does not. `MiscFunctions.cs` contains only class `MFunctions`
with two methods, `valid_file_header` and `tokenize`, and neither is
called by `OffsetsClass`, `Savegame`, or the raw branch of
`Fallout3VE.load_file`. All `ByteFunctions.*` and `Conv.*` helpers live in
the external binary-only `XLib.dll`. Their exact semantics are pinned in
section 3 from the IL disassembly and black-box probes recorded in
`/tmp/webve-spec/conv-spec.md`, which the verified harness corroborates.

---

## 1. Header parse

### 1.1 Raw-mode detection (Fallout3VE.cs `load_file`, fork code)

Before any parsing:

```
1. Read up to the first 11 bytes of the file (loop until 11 bytes read
   or EOF). Let n = number of bytes actually read.
2. isStfs = (n >= 4) and (bytes start with "CON " or "LIVE" or "PIRS").
   Note the trailing space in "CON ": "CONX" is not STFS.
3. isRaw  = (n >= 11) and (bytes start with "FO3SAVEGAME", 11 ASCII
   bytes: 46 4F 33 53 41 56 45 47 41 4D 45).
4. If neither: reject the file (C# shows an error and load_file returns
   false). The NRO is raw-only, so it also rejects the STFS case.
5. Raw branch: cleanbuffer = the entire file, verbatim. No unwrapping,
   no stripping. Byte 0 of the file is byte 0 of the parse buffer.
```

The same 11 magic bytes are what `MFunctions.valid_file_header` checks
(first 11 bytes equal to `FO3SAVEGAME`), although `load_file` does not
call that helper.

The fork parses into fresh locals (`newOffsets`, `newSavegame`) and only
commits them as the loaded state after the whole parse succeeds. The C++
port must do the same: parse into a temporary object; on any failure from
section 6, discard it, keep any previously loaded save untouched, and
never write.

### 1.2 `Savegame.break_down(data)`: slice boundaries

Called once at construction and again after every successful
`savegame_update` (section 4.6). It performs these steps in this order:

```
1. Header extent: scan x = 0, 1, 2, ... while data[x] != 0xFF, counting.
   header = copy of data[0 .. size), where size = index of the FIRST
   0xFF byte in the file. The 0xFF byte itself is not included.
   There is no header length field; the first 0xFF is the only rule.
   (The web fields spec reports the first 0xFF on the verified fixture
   at offset 15896, so the fixture header slice is 15896 bytes. This is
   a fixture fact, not a rule; do not hardcode it.)
2. formid_table    = BytePeice(data, size_formid,
                               end_formid - size_formid)
   This slice INCLUDES the 4-byte count field at size_formid, followed
   by `identifiers` 4-byte entries. See section 2.7 for size_formid,
   formid_start and end_formid.
3. player_inventory = BytePeice(data, inventory_fitem,
                                inventory_eitem - inventory_fitem)
   Slice is [inventory_fitem, inventory_eitem). See section 2.8.
4. player_special   = BytePeice(data, special_str, 7)
   The contiguous 7-byte SPECIAL block. See section 2.6.
5. read_loadorder()   (section 1.4)
6. read_header()      (section 1.3)
7. read_special(), read_exp(), read_weight(), read_hp(), read_action(),
   read_damage(), read_crit(), read_karma(), read_radr(), read_skills(),
   read_speed(), read_reload(), read_throw(), read_playersize(),
   read_h20(), read_sleep(), read_damaget()
   Each is a single BytePeice of the width given in sections 7.2 to 7.4.
```

### 1.3 `read_header()`: the pipe split and exact field indices

```
parts = ASCII-decode(header) split on '|' (0x7C)
player_name     bytes = Default-encode(parts[6])
player_karma    bytes = Default-encode(parts[8])    (karma STRING)
player_level    bytes = Default-encode(parts[9])    (binary, see below)
player_location bytes = Default-encode(parts[11])
player_time     bytes = Default-encode(parts[13])
```

Exact split indices (this is the complete set `read_header` reads; no
other header field is read):

| Split index | Meaning | C# property | Display use |
|---|---|---|---|
| 6 | player name (text) | `savegame_player_name` | name |
| 8 | karma title (text, e.g. Drifter) | `savegame_player_karma` | karma string |
| 9 | level, 4 raw binary bytes, LE int32, NOT ASCII digits | `savegame_player_level` | level (section 7.1) |
| 11 | location (text) | `savegame_player_location` | location |
| 13 | playtime (text, e.g. 000.17.36) | `savegame_player_time` | playtime |

Notes the implementer must not miss:

- The header is decoded with `Encoding.ASCII` for the split, then each
  extracted field is re-encoded with `Encoding.Default` (the Windows ANSI
  code page) into the stored byte array, and the UI decodes the stored
  bytes again with `Encoding.ASCII`. For pure ASCII values all three
  steps are the identity. In C++: store the raw field bytes as found
  between the delimiters and treat them as the string; do not transcode.
- The segments at the even indices around the text fields (5, 7, 10, 12
  on the fixture) are the game's own 2-byte LE length prefixes, which
  fall out as their own split entries. The parser never reads them. Do
  not "parse" them and do not use them to locate fields; the fixed
  indices 6, 8, 9, 11, 13 are the rule.
- Field 9 on the fixture is the 4 bytes `01 00 00 00`. Displayed as ASCII
  it looks like a control character followed by NULs; that is expected,
  not corruption. The numeric level comes from `Conv.ToInt32(bytes,
  false)` = LE int32 = 1 (section 3.3).
- If the split produces fewer than 14 parts, indexing `parts[13]`
  throws in C#. That is a load failure (section 6).

### 1.4 `read_loadorder()`: load order slice

```
1. addon_value = Conv.ToInt32(BytePeice(data, load_order_offset - 1, 1),
   true)                       // single byte; flag is a no-op at width 1
2. max_count = addon_value * 2
3. Scan x from (load_order_offset + 1), counting bytes equal to 0x7C,
   until count == max_count. size = number of bytes scanned (x ends one
   past the byte that reached max_count, because size increments on
   every iteration including the final delimiter byte).
4. load_orders = BytePeice(data, load_order_offset + 1, size)
5. parts = ASCII-decode(load_orders) split on '|'
6. load_seq = parts at odd positions in iteration order: keep parts[1],
   parts[3], parts[5], ... (the C# uses an alternating toggle starting
   with "skip the first"). The kept entries are plugin file names.
```

`load_seq` is display/database data only (DLC count and list). Nothing
writes it. `load_order_offset` itself is computed in section 2.4.

---

## 2. The full OffsetsClass scan

`load_offsets()` runs once at load, in exactly this order. Offsets are
never recomputed on save. C++ must compute them once per load and keep
them fixed across edits, exactly as the C# does.

```
 #  step (C# method)              produces
 1  set_level_offset()            plevel
 2  set_name_offsets()            pname_first, pname_last (via get_name())
 3  set_load_offsets()            load_offs
 4  set_statstart()               statstart (stat_start_offset)
 5  set_special_offests()         special_str .. special_luc   [needs 2]
 6  set_fid_offests()             formid_size, formid_start, formid_end,
                                   pdata_offset
 7  set_inv_offsets()             pinv_end, pinv_start, pinv_fitem,
                                   pinv_eitem                   [needs 6;
                                   calls fid_array(), section 5]
 8  set_exp_offset()              experiance                   [needs 4]
 9  set_weight_offset()           pcweight (cweight)           [needs 4]
10  set_health_offset()           phealth                      [needs 4]
11  set_action_offset()           pactionp                     [needs 4]
12  set_damage_offset()           pdamager                     [needs 4]
13  set_crit_offset()             pcrit                        [needs 4]
14  set_karma_offset()            pkarma                       [needs 4]
15  set_rad_offset()              pradresist                   [needs 4]
16  set_speed_offset()            pspeed                       [needs 4]
17  set_reload_offset()           preload                      [needs 4]
18  set_throw_offset()            pthrow                       [needs 4]
19  set_player_size()             psize                        [needs 4]
20  set_skills_offsets()          13 skill offsets             [needs 4]
21  set_level2_offset()           plevel2        [needs 1 and 8]
22  set_player_h20()              ph20                         [needs 4]
23  set_player_sleep()            psleep                       [needs 4]
24  set_player_damaget()          pdamaget                     [needs 4]
```

`set_player_names_offsets()` exists in the C# but is empty and is never
called; the `names`/`pnames` field stays 0 forever. Do not implement it.

All search helpers below have the exact XLib semantics of section 3,
including: a missed forward or reverse search returns 0, not -1; a
forward search never checks a match position `i` with
`i >= H - pattern_length`; a reverse search never checks a position
`p <= pattern_length`. These are load-bearing, not trivia: several
offsets below are computed from search results without any miss check in
the C#, so the C++ port must add the explicit checks listed in section 6
at exactly the points named there, and otherwise transcribe the
arithmetic unchanged.

### 2.1 Step 1: `plevel` (OffsetsClass `player_level`)

```
plevel = 0; y = 0
while y < 9:
    if data[plevel] == 0x7C: y = y + 1
    plevel = plevel + 1
// result: plevel = (index of the 9th 0x7C in the file) + 1
```

That is the first byte of header split field 9, the level field, which
matches section 1.3. If fewer than 9 pipe bytes exist in the file, the
C# loop indexes past the end and throws: load failure (section 6).

### 2.2 Step 2: name offsets

`get_name()` first:

```
start = 0; stop = 0; count = 0
for x = 0 to 499:                       // first 500 bytes ONLY
    if data[x] == 0x7C: count = count + 1
    if count == 5: start = x
    if count == 6: stop = x
name_bytes = BytePeice(data, start + 2, stop - start - 1)
name = Default-decode(name_bytes)
```

Read the loop literally, because its net effect is subtle: `start` and
`stop` are reassigned on every iteration while the count holds, so
`start` ends as the last index scanned while `count == 5` (the byte just
before the 6th pipe) and `stop` ends as the last index scanned while
`count == 6` (the byte just before the 7th pipe). Therefore
`BytePeice(data, start + 2, stop - start - 1)` is exactly the bytes
between the 6th and 7th pipe bytes, i.e. header split field 6, the
player name, with no length prefix included. In C++ you may either
transcribe the loop or extract field 6 directly; the result must be
identical, including the 500-byte window limit. If the 6th or 7th pipe
is not inside the first 500 bytes, `stop - start - 1` is zero, negative
or garbage and the C# slice throws or yields a wrong name: treat as
load failure (section 6).

Then:

```
occurrences = ByteSearchAll(data, name, 0)   // string overload, sec. 3.5
pname_first = occurrences[0]                 // first occurrence (header)
pname_last  = occurrences[1]                 // SECOND occurrence
```

Despite its name, `pname_last` is the second occurrence, not the last,
even if the name occurs 3 or more times. If the name occurs fewer than
2 times, indexing `occurrences[1]` throws in C#: load failure.

### 2.3 Step 4 anchor first (used by steps 8 to 24): `statstart`

Although it runs as step 4, the stat anchor is presented here before
the sections that consume it:

```
statstart = ByteSearchFirst(data,
    { 0x7C, 0xF4, 0x0F, 0x49, 0x40, 0x7C }, 0)
```

6-byte pattern: pipe, then the 4 bytes `F4 0F 49 40` (the LE float32
bit pattern of pi, approx. 3.1415927), then pipe. `statstart` is the
index of the leading pipe. Every offset in sections 2.9 and 2.10 is
`statstart` minus a constant. A miss returns 0 under XLib semantics,
which would make every derived offset negative or wrong; the C# never
checks this. The C++ port must check it (section 6).

### 2.4 Step 3: `load_offs` (OffsetsClass `load_order_offset`)

```
HDRPAT = { 0x7C, 0x0D, 0x00, 0x7C,
           0x46, 0x61, 0x6C, 0x6C, 0x6F, 0x75, 0x74,   // "Fallout"
           0x4E, 0x56,                                  // "NV"
           0x2E, 0x65, 0x73, 0x6D,                      // ".esm"
           0x7C }                                       // 18 bytes total
load_offs = ByteSearchFirst(data, HDRPAT, 0)
```

The pattern as text is `"|" + 0x0D 0x00 + "|FalloutNV.esm|"`.
`load_offs` is the index of its leading pipe. The byte at
`load_offs - 1` is the addon count used in sections 1.4 and 2.7.

### 2.5 Step 5: SPECIAL offsets

Seven consecutive single bytes ending 5 bytes before `pname_last`:

```
for y = 0 to 6:
    special_offset[y] = pname_last - 0x0B + y
special_str = special_offset[0]   // pname_last - 11
special_per = special_offset[1]   // pname_last - 10
special_end = special_offset[2]   // pname_last - 9
special_cha = special_offset[3]   // pname_last - 8
special_int = special_offset[4]   // pname_last - 7
special_agi = special_offset[5]   // pname_last - 6
special_luc = special_offset[6]   // pname_last - 5
```

### 2.6 Step 6: FormID table and player data offset (`set_fid_offests`)

```
1. head = ByteSearchFirst(data, HDRPAT, 0)     // fresh search; in a
                                               // valid save == load_offs
2. addon_count = Conv.ToInt32(BytePeice(data, head - 1, 1), true)
                                               // one byte; value 0..255
3. Advance head past (addon_count * 2 + 1) pipe bytes, counting the
   pattern's own leading pipe as the first:
       x = 0
       while x < (addon_count * 2 + 1):
           if data[head] == 0x7C: x = x + 1
           head = head + 1
   // result: head = (index of the (2*addon_count+1)-th pipe at or
   // after the original head) + 1
4. formid_size  = Conv.ToInt32(BytePeice(data, head, 4), false)  // LE
   WARNING: despite the name, formid_size is an ABSOLUTE FILE OFFSET:
   the offset of the FormID table's count field. It is not a size.
5. formid_start = formid_size + 4              // first entry byte
6. identifiers  = BitConverter.ToInt32(data, formid_size)
                                               // LE int32 AT formid_size
7. formid_end   = formid_start + identifiers * 4
   // table slice for break_down: [formid_size, formid_end),
   // length 4 + identifiers*4
8. pdata_offset = Conv.ToInt32(BytePeice(data, head + 0xC, 4), false)
   // head is the ADVANCED value from step 3. Exposed as
   // OffsetsClass.player_data; Savegame never consumes it. Compute it
   // for parity; the editor does not use it.
```

Cross-check values reported by the web fields spec for the verified
fixture: `formid_size` reads as 0x1B0B84, the count there is 7522,
`formid_start` = 0x1B0B88, `formid_end` = 0x1B0B88 + 7522*4 = 1802512,
file length 1802529. These are consistent with the arithmetic above.

### 2.7 Step 7: inventory offsets (`set_inv_offsets`), including fid_array()

```
1. idx = fid_array()                            // section 5; the
                                                // Pimp-Boy branch point
2. noff = HexToBytes("7C" + idx.ToString("X6") + "7C")
   // exactly 5 bytes: { 0x7C, (idx>>16)&0xFF, (idx>>8)&0xFF,
   // idx&0xFF, 0x7C }  i.e. pipe, idx as 3-byte BE, pipe
3. pinv_end   = ByteSearchLast(data, noff, 0)
4. pinv_start = ByteSearchFirstReverse(data,
                    { 0x7C, 0x00, 0x00, 0x80, 0x3F }, pinv_end)
   // nearest match at or before pinv_end of pipe + the BE-looking
   // bytes of float 1.0; result is the index of its pipe byte
5. pinv_fitem: forward scan for the first item:
       pinv_fitem = 0                            // C# default if no match
       for x = pinv_start; x < data.size(); x++:
           if data[x] == 0x7C and data[x+4] == 0x7C
              and data[x+9] == 0x7C:
               pinv_fitem = x; break
   // the C# reads data[x+4] and data[x+9] with no bounds check; near
   // EOF that throws in C#. C++ must bounds-check and fail the load
   // instead of reading out of bounds (section 6).
6. pinv_eitem = ByteSearchFirst(data,
                    { 0x7C, 0x00, 0x00, 0x00, 0x7C }, pinv_fitem) - 0x15
```

`fid_array()` itself (full treatment in section 5):

```
identifiers = BitConverter.ToInt32(data, formid_size)     // LE, as 2.6.6
fid_data    = BytePeice(data, formid_size, formid_end - formid_size)
fid_arr[x]  = BitConverter.ToInt32(fid_data, x * 4)  for x in 0..identifiers-1
// NOTE: fid_data starts AT the count field, so fid_arr[0] is the count
// itself, fid_arr[1] is the first real FormID entry, and so on. The
// returned index is an index into THIS array. Replicate exactly; do
// not "correct" the off-by-one.
// then the branch of section 5 returns an index, or 0 if not found.
```

### 2.8 Steps 8 to 19 and 22 to 24: stat offsets from statstart

Each setter is a single subtraction. The commented-out predecessor
constants in the C# (in almost every case exactly 0x02 larger) are dead;
only the active constants below are correct.

| C++ field name | OffsetsClass getter | SGOffsets property | Formula |
|---|---|---|---|
| experiance | `experiance` | `pexperiance` | `statstart - 0x02AC` |
| cweight | `cweight` | `pcweight` | `statstart - 0x02DF` |
| health | `health` | `phealth` | `statstart - 0x02D0` |
| actionpoints | `actionpoints` | `pactionp` | `statstart - 0x02E4` |
| damage_res | `damage_res` | `pdamager` | `statstart - 0x02C6` |
| crit | `crit` | `pcrit` | `statstart - 0x02D5` |
| karma | `karma` | `pkarma` | `statstart - 0x02AD` |
| rad_resist | `rad_resist` | `pradresist` | `statstart - 0x02BC` |
| player_speed | `player_speed` | `pspeed` | `statstart - 0x02B7` |
| player_reload | `player_reload` | `preload` | `statstart - 0x02EE` |
| player_throw | `player_throw` | `pthrow` | `statstart - 0x0307` |
| player_size | `player_size` | `psize` | `statstart - 0x002F` |
| player_h20 | `player_h20` | `ph20` | `statstart - 0x01B3` |
| player_sleep | `player_sleep` | `psleep` | `statstart - 0x01A9` |
| player_damagetol | `player_damagetol` | `pdamaget` | `statstart - 0x01A4` |

Overlap warning, normative: `karma` (statstart - 0x2AD) and `experiance`
(statstart - 0x2AC) overlap. The karma field occupies bytes
`[statstart-0x2AD, statstart-0x2A9)` and the XP field occupies
`[statstart-0x2AC, statstart-0x2A8)`; they share 3 bytes. They are two
views of the same buffer, not independent storage. Editing one changes
the decoded value of the other, exactly as in the C#. This is the root
of the XP anomaly in section 8. Do not separate them, do not reorder
the writes of section 4 (karma is written before XP, and the XP write
then overwrites karma bytes 1 to 3).

### 2.9 Step 20: skill offsets from statstart

| C++ field name | OffsetsClass getter | Formula |
|---|---|---|
| barter | `barter` | `statstart - 0x0298` |
| eweapons | `eweapons` | `statstart - 0x03A8` |
| explo | `explo` | `statstart - 0x0273` |
| lockpick | `lockpick` | `statstart - 0x026E` |
| medicine | `medicine` | `statstart - 0x0269` |
| melee | `melee` | `statstart - 0x0264` |
| repair | `repair` | `statstart - 0x025F` |
| science | `science` | `statstart - 0x025A` |
| guns | `guns` | `statstart - 0x0255` |
| sneak | `sneak` | `statstart - 0x0250` |
| speech | `speech` | `statstart - 0x024B` |
| survival | `survival` | `statstart - 0x0246` |
| unarmed | `unarmed` | `statstart - 0x0241` |

The mostly regular 5-byte spacing and the two outliers are both real:
`barter` at -0x0298 (a 0x25 gap above `explo`) and `eweapons` at
-0x03A8 (far above the rest). The commented-out first block in
`set_skills_offsets` had barter -0x0282 and eweapons -0x0278; those are
dead. Use the active values above for both read and write.

### 2.10 Step 21: `plevel2` (OffsetsClass `player_level2`)

```
temp = BytePeice(data, plevel, 4)
tmp  = BitConverter.ToInt32(temp, 0)      // computed, never used; the
                                          // C# computes it and drops it
plevel2 = ByteSearchFirstReverse(data, SwapEndian(temp), experiance)
// SwapEndian reverses the 4 bytes; the search starts at experiance
// (the active code; a commented-out version searched from pname_last).
```

`plevel2` is computed but never written by `save_file` (its write is
commented out, section 4.5). Compute it for parity; do not write through
it.

---

## 3. XLib Conv and ByteFunctions semantics, per call site

XLib source is not in the repo; the semantics below are the IL-verified
and probe-verified results recorded in `/tmp/webve-spec/conv-spec.md`.
Implement these helpers once, exactly, and use them at the call sites
listed. Do not substitute naive equivalents: the search miss value, the
search bounds, and the undersized-array behaviour all differ from the
obvious implementation and all occur at real call sites.

### 3.1 `BytePeice(data, start, length)` returns byte array

- Allocates a zero-filled array of exactly `length` bytes. For each
  position: if `start + i < data.size()`, copy `data[start + i]`, else
  leave the zero. Overrun at end of file is zero-padded, never truncated
  and never an error; `start >= data.size()` yields an all-zero array of
  `length` bytes; `length == 0` yields an empty array.
- `start < 0` throws in C# (IndexOutOfRangeException); `length < 0`
  throws (OverflowException). In C++: treat either as a hard error from
  the helper (the load-failure checks of section 6 should normally catch
  the conditions that would produce them before any BytePeice call).

C++ equivalent:

```cpp
std::vector<uint8_t> BytePeice(const std::vector<uint8_t>& d, int start, int len) {
    // caller guarantees start >= 0 and len >= 0 (see section 6)
    std::vector<uint8_t> out((size_t)len, 0);
    if (start < (int)d.size()) {
        int n = std::min(len, (int)d.size() - start);
        if (n > 0) memcpy(out.data(), d.data() + start, (size_t)n);
    }
    return out;
}
```

### 3.2 `SwapEndian(bytes)` and `HexToBytes(str)`

- `SwapEndian`: `Array.Reverse` on the whole array, in place, returning
  the same array. C++: `std::reverse(b.begin(), b.end())`. Only active
  use in the parser: the 4-byte array in `set_level2_offset` (section
  2.10), where only the returned (reversed) value is used.
- `HexToBytes`: remove all `" "`, then all `"-"`, then all `"0x"`, then
  all `"0X"` (in that order); if the remaining length is odd, prepend
  `"0"`; parse successive 2-character pairs as hex bytes. An invalid
  pair throws FormatException in C#; in C++ treat it as a hard error.
  Only parser use: building `noff` in section 2.7, where the input is
  always well formed (`"7C" + 6 hex digits + "7C"`).

### 3.3 Conv readers: `ToInt16`, `ToInt32`, `ToSingle`, each with its swap flag

IL structure, identical for all three: if the bool argument is true, the
entire input array is reversed first (in place, via SwapEndian); then a
native-endian (LE on the host) load of the type size runs from byte 0
of the (possibly reversed) array, with no length check. `ToSingle` is
`ToInt32` followed by a pure bit reinterpretation as float32: no numeric
conversion anywhere.

Meaning of the bool, settled: it is a BigEndian flag.

- `false`: no swap. Value = LE decode of the input bytes.
- `true`: reverse the whole array first, then LE decode. For an
  exact-size input this is exactly a BE decode.

Undersized and oversized inputs (the port must reproduce this, because
real call sites depend on it):

- Oversized, `false`: only the first N bytes are consumed (N = type
  size).
- Oversized, `true`: the whole array is reversed first, so the value
  comes from the last N bytes, read BE.
- Undersized: missing bytes behave as 0x00, i.e. the value is the
  present bytes zero-padded on the right after the optional whole-array
  reversal. Concretely: a 1-byte input decodes to that byte's value for
  both ToInt16 and ToInt32, under either flag. A 3-byte input with
  `true` decodes as `b[0]<<16 | b[1]<<8 | b[2]`.
- Empty input throws IndexOutOfRangeException; null throws
  NullReferenceException. C++: the parser never legitimately passes an
  empty slice to a Conv reader; treat it as a hard error.
- Side effect: with `true`, the caller's array is left reversed. All
  parser call sites pass fresh BytePeice results, so this is invisible;
  in C++, pass a copy if you reuse a buffer.

General C++ equivalent (byte-exact for every observed case):

```cpp
template <typename T, typename Getter>
T ConvRead(const std::vector<uint8_t>& in, bool swap, Getter getLE) {
    std::vector<uint8_t> b = in;                 // copy: C# swap mutates
    if (swap) std::reverse(b.begin(), b.end());  // whole array
    uint8_t buf[sizeof(T)] = {0};                // zero-pad on the right
    size_t n = std::min(b.size(), sizeof(T));    // first N bytes if long
    memcpy(buf, b.data(), n);
    return getLE(buf);                           // LE decode of buf
}
// ToInt32:  ConvRead<int32_t>(b, swap, [](auto p){ int32_t v; memcpy(&v,p,4); return v; })
//           on a little-endian host (the Switch is little-endian);
//           otherwise assemble bytes explicitly.
// ToInt16:  same with 2 bytes. ToSingle: ToInt32 bits reinterpreted
//           as float (memcpy the int32 into a float).
```

For exact-size inputs this collapses to: `false` = LE read, `true` =
BE read. Use the general form wherever a call site can pass 1 or 3
bytes.

Every Conv reader call site in the parser and editor, with the flag
actually used:

| Call site | Call | Input | Flag | Effective decode |
|---|---|---|---|---|
| Offsets.cs `set_fid_offests` | `Conv.ToInt32(BytePeice(data, head - 1, 1), true)` | 1 byte | true | the byte itself (0 to 255); flag is a no-op at width 1 |
| Offsets.cs `set_fid_offests` | `Conv.ToInt32(BytePeice(data, head, 4), false)` | 4 bytes | false | LE int32 (formid_size, an offset) |
| Offsets.cs `set_fid_offests` | `Conv.ToInt32(BytePeice(data, head + 0xC, 4), false)` | 4 bytes | false | LE int32 (pdata_offset) |
| Savegame.cs `read_loadorder` | `Conv.ToInt32(BytePeice(data, load_order_offset - 1, 1), true)` | 1 byte | true | the byte itself |
| Fallout3VE.cs `load_stats` | `Conv.ToInt32(savegame_player_level, false)` | 4 bytes (header field 9) | false | LE int32 (the displayed level) |
| Fallout3VE.cs `load_stats` | `Conv.ToInt16(savegame_special_*, true)` x7 | 1 byte each | true | the byte itself; SPECIAL value = `bytes[0]` |
| Fallout3VE.cs `load_skills` | `Conv.ToSingle(savegame_player_<skill>, false)` x13 | 4 bytes each | false | LE float32 bit reinterpretation |
| Items.cs (out of editor scope, listed for completeness) | `Conv.ToInt32(BytePeice(item, 1, 3), true)` | 3 bytes | true | `b[0]<<16 \| b[1]<<8 \| b[2]` |
| Items.cs | `Conv.ToInt32(BytePeice(item, 5, 4), false)` | 4 bytes | false | LE int32 |

Everything else numeric in the parser uses .NET `BitConverter`, which
on the author's little-endian host is plain LE with no swap:
`BitConverter.ToInt32(data, off)` (FormID count and entries),
`BitConverter.ToSingle(bytes, 0)` (XP and all extra stats on read),
`BitConverter.GetBytes(...)` (all writes in section 4). In C++ these
are plain LE loads and stores at the offset.

### 3.4 Conv writers: `Conv.GetBytes(value, swap)`

Allocate a fresh array of the type size, store the value LE, then if
`swap` is true reverse the array. So `false` gives LE bytes and `true`
gives BE bytes. Verified examples: `GetBytes(123456f, false)` =
`00 20 F1 47`; `GetBytes(123456f, true)` = `47 F1 20 00`.

The only active Conv.GetBytes call in the whole app is
`Conv.GetBytes((float)cdn, false)` in `update_item_cdn`
(Fallout3VE.cs), an item-condition write outside the save_file write
set. No part of `save_file` uses Conv.GetBytes: every save_file write
uses `BitConverter.GetBytes`, i.e. plain LE. The C++ port of the editor
core therefore needs no Conv writer at all; if item editing is added
later, its float writer is LE float32, identical to BitConverter.

### 3.5 ByteFunctions searches: exact bounds and miss values

All forward searches share one loop shape. Let `H = data.size()` and
`N = pattern.size()`.

`ByteSearchFirst(data, pattern, start)`:

- Checks candidate positions `i = start, start+1, ...` only while
  `i < H - N` (strict). The last position ever checked is `H - N - 1`.
  A match that ends exactly at EOF (match at `i = H - N`) is NOT found.
  A single-byte pattern equal to the file's final byte is NOT found.
- Returns the first (lowest) matching `i`. Overlapping matches are
  found (step 1).
- On miss it returns 0, not -1, and never throws. A return of 0 is
  therefore ambiguous: real match at 0 or miss. Parser callers never
  disambiguate; section 6 tells the C++ port where it must add its own
  validation.
- Empty pattern: returns `start` if `start < H`, else 0.
- Negative `start` throws in C#. C++: hard error.

```cpp
int ByteSearchFirst(const std::vector<uint8_t>& h,
                    const std::vector<uint8_t>& n, int start) {
    for (int i = start; i < (int)h.size() - (int)n.size(); i++) {
        bool ok = true;
        for (size_t j = 0; j < n.size(); j++)
            if (h[i + j] != n[j]) { ok = false; break; }
        if (ok) return i;
    }
    return 0;
}
```

`ByteSearchLast(data, pattern, start)`: identical scan and bound, but
records each match and continues; returns the last match inside
`[start, H - N - 1]`, or 0 on miss. Only parser use: `pinv_end`
(section 2.7).

`ByteSearchAll(data, pattern, start)`: identical scan and bound;
returns all match indices in ascending order; empty list on miss. The
overload used for the name takes a `string`: each character is compared
as `(byte)char`, i.e. truncated to its low byte. Only parser use:
`set_name_offsets` (section 2.2), whose result is indexed `[0]` and
`[1]` unconditionally.

`ByteSearchFirstReverse(data, pattern, start)`:

- If `start == 0`, C# substitutes `start = H` and then the first probe
  reads `data[H]` and throws IndexOutOfRangeException. Any `start` with
  `start + N > H` likewise throws on the first probe. The two real call
  sites (`plevel2` from `experiance`, `pinv_start` from `pinv_end`)
  pass in-bounds non-zero starts where the pattern fits at `start`.
  C++: require `start > 0` and `start + N <= H` at these call sites and
  fail the load otherwise (section 6); do not silently clamp, because
  the returned values depend on the bound below.
- Checked positions are `p = start, start-1, ...` only while `p > N`
  (strict). Positions `p <= N` are never checked: a match starting at
  0, 1, ..., N is invisible to this function.
- Returns `p` on the first (highest) match; returns 0 on miss.

```cpp
int ByteSearchFirstReverse(const std::vector<uint8_t>& h,
                           const std::vector<uint8_t>& n, int start) {
    int p = start;  // caller guarantees start > 0 and start + n.size() <= h.size()
    while (p > (int)n.size()) {
        bool ok = true;
        for (size_t j = 0; j < n.size(); j++)
            if (h[p + j] != n[j]) { ok = false; break; }
        if (ok) return p;
        p--;
    }
    return 0;
}
```

Not used by the parser, do not port: `ByteSearchLastReverse` (a stub
that returns 0), `ByteSearchAllReverse` (a stub returning a list
containing only 0), `ByteSearchValid`, `ByteSearchReverseValid`,
`ByteEmpty`, `BytesToHex`, and the Conv `ToUInt*` / `ToInt64` /
`ToDouble` readers and remaining GetBytes overloads (they follow the
same pattern if ever needed).

### 3.6 `MFunctions` (MiscFunctions.cs): relevance

- `valid_file_header(byte[])`: true iff the first 11 bytes equal
  `FO3SAVEGAME`. Not called by `load_file` (which inlines the same
  check), but the bytes are the raw-mode magic of section 1.1.
- `tokenize(byte[], char)`: returns the indices of every occurrence of
  a delimiter byte. Not called anywhere in the offset code, which
  re-implements delimiter counting inline. Do not port.

---

## 4. The complete save_file() write set, in execution order

`save_file()` (Fallout3VE.cs) has four try/catch blocks followed by the
file write. Every field write goes through
`savegame_update(offset, bytes)` (section 4.6). Total: 35 values in 32
`savegame_update` calls: 7 SPECIAL (one 7-byte call), 13 skills, 14
extra stats, 1 XP. Offsets are the frozen load-time offsets of
section 2; they are never recomputed. In the C#, a failure inside one
block shows an error and the remaining blocks still run; in the C++
port, work on an in-memory copy and only replace the file after all
writes succeed, which is stricter and produces identical output for
every input the C# handles successfully.

### 4.1 Block 1: SPECIAL, one 7-byte write (confirmed)

```
for each attribute in order Str, Per, End, Cha, Int, Agi, Luc:
    buffer = BitConverter.GetBytes((int16)ui_value)   // 2 bytes, LE
    special_array[i] = buffer[0]                      // LOW BYTE ONLY
savegame_update(offsets.special_str, special_array)   // 7 bytes
```

Confirmed: yes, SPECIAL is written as a single 7-byte array at
`special_str`, which lands exactly on the 7 consecutive SPECIAL bytes
of section 2.5, in Str, Per, End, Cha, Int, Agi, Luc order. Each value
is cast to int16, encoded LE, and only its low byte is kept, so values
wrap modulo 256; there is no range clamp in this block (any clamp in
the C# comes from the form control, not the writer).

### 4.2 Block 2: skills, 13 writes, in this exact order

Order: Barter, Energy Weapons, Explosives, Guns, Lockpick, Medicine,
Melee, Repair, Science, Sneak, Speech, Survival, Unarmed.

Each write is identical in form:

```
float v = float.Parse(ui_value.ToString())   // text round-trip of the
                                             // displayed value
savegame_update(offsets.<skill>, BitConverter.GetBytes(v))  // 4-byte LE float32
```

| Order | Skill | C# offset field (OffsetsClass) | Size | Write encoding |
|---|---|---|---|---|
| 1 | Barter | `barter` | 4 | LE float32 |
| 2 | Energy Weapons | `eweapons` | 4 | LE float32 |
| 3 | Explosives | `explo` | 4 | LE float32 |
| 4 | Guns | `guns` | 4 | LE float32 |
| 5 | Lockpick | `lockpick` | 4 | LE float32 |
| 6 | Medicine | `medicine` | 4 | LE float32 |
| 7 | Melee Weapons | `melee` | 4 | LE float32 |
| 8 | Repair | `repair` | 4 | LE float32 |
| 9 | Science | `science` | 4 | LE float32 |
| 10 | Sneak | `sneak` | 4 | LE float32 |
| 11 | Speech | `speech` | 4 | LE float32 |
| 12 | Survival | `survival` | 4 | LE float32 |
| 13 | Unarmed | `unarmed` | 4 | LE float32 |

The `float.Parse(value.ToString())` round-trip means the written float
is the float closest to the decimal text of the (already int-truncated
for display) UI value. In the NRO, if the UI holds the value as an
integer or as text, reproduce this: parse the displayed decimal text
to float32, then store LE. If the UI holds a float32 directly, storing
it directly differs only for values whose float32 to text to float32
round-trip is lossy; standard shortest-round-trip formatting makes
them identical.

### 4.3 Block 3: extra stats, 14 writes, in this exact order

Same write form as section 4.2 (`float.Parse(ui.ToString())`, then
4-byte LE float32 via `BitConverter.GetBytes`):

| Order | Stat | C# offset field (OffsetsClass) | Task-brief name | Size | Write encoding |
|---|---|---|---|---|---|
| 1 | Carry weight | `cweight` | cweight | 4 | LE float32 |
| 2 | Health | `health` | health | 4 | LE float32 |
| 3 | Action points | `actionpoints` | actionpoints | 4 | LE float32 |
| 4 | Damage resistance | `damage_res` | damage_res | 4 | LE float32 |
| 5 | Radiation resistance | `rad_resist` | rad_resist | 4 | LE float32 |
| 6 | Karma (numeric) | `karma` | karma | 4 | LE float32 |
| 7 | Crit chance | `crit` | crit | 4 | LE float32 |
| 8 | Speed multiplier | `player_speed` | player_speed | 4 | LE float32 |
| 9 | Reload speed | `player_reload` | player_reload | 4 | LE float32 |
| 10 | Throw distance | `player_throw` | player_throw | 4 | LE float32 |
| 11 | Player size | `player_size` | player_size | 4 | LE float32 |
| 12 | H2O | `player_h20` | player_h20 | 4 | LE float32 |
| 13 | Sleep | `player_sleep` | player_sleep | 4 | LE float32 |
| 14 | Damage threshold | `player_damagetol` | player_damagetol | 4 | LE float32 |

Order is observable: the karma write (order 6) runs before the XP
write (section 4.4), and because the fields overlap (section 2.8), the
later XP write overwrites karma bytes 1 to 3. Preserve the order.

### 4.4 Block 4: XP, one write, and the negative-input quirk

```
of_xp = BitConverter.ToSingle(savegame_player_exp, 0)  // current stored
                                                       // XP float, LE
xp    = (float)ui_numXP_value
if xp < 0: xp = of_xp - xp          // i.e. of_xp + |xp|
savegame_update(offsets.experiance, BitConverter.GetBytes(xp))
// 4-byte LE float32 at experiance
```

(The block also computes `oi_xp = (int)of_xp`, which is never used, and
parses the UI level into a local `lvl`, which is then dropped; see
section 4.5.)

Negative-input quirk, and whether the NRO port needs it: the quirk is a
WinForms UI convention, not a file-format rule. In the C# UI, typing a
negative XP value does not store a negative XP; it stores
`old_stored_float - typed_value`, i.e. it adds the magnitude to the
current XP. The core writer (`savegame_update` plus `BitConverter.
GetBytes`) has no such logic; the adjustment happens entirely in
`save_file` before the write, using the pre-edit stored float.

Decision for the NRO port: the core save function must take the final
float to store and write it verbatim, with no negative adjustment. If
(and only if) the NRO UI chooses to offer the same "type a negative
number to add that much XP" gesture, implement the adjustment in the
UI layer, computed as `xp_to_store = stored_xp_float - entered_value`
when `entered_value < 0`, using the stored float as decoded at load
(not the int-truncated display value). Do not put it in the writer:
byte-parity tests (section 8) drive the writer with final values such
as 123456.0f and expect exactly those bytes.

### 4.5 Level is NOT written

Explicitly: `save_file` does not write the level. All three candidate
writes are commented out in the shipped C# and must stay out of the
port:

```
//savegame.savegame_update(offsets.player_level, BitConverter.GetBytes(lvl));
//savegame.savegame_update((offsets.experiance + 0x2f8), BitConverter.GetBytes(lvl));
//savegame.savegame_update(offsets.player_level2,
//                         ByteFunctions.SwapEndian(BitConverter.GetBytes(lvl)));
```

`Savegame.savegame_lvlupdate(int)` (which finds the 8th pipe in the
header slice and writes a 4-byte LE int32 just after it, at the start
of split field 9) exists but has no caller anywhere in Fallout3VE.cs.
Do not call its equivalent from the NRO save path.

Also not written by `save_file`, read-only in the editor: player name,
location, karma string, playtime, load order, FormID table, inventory.
Item quantity, item FormID and item condition are written only through
separate operations (`update_item_qty`, `update_item_fid`,
`update_item_cdn` in Fallout3VE.cs, via `savegame_update`,
`savegame_fidupdate` and `savegame_cdnupdate`), never during
`save_file`. They are outside this spec's write set; if the NRO adds
item editing later it needs its own spec pass over Items.cs.

### 4.6 `savegame_update` semantics and the final file write

```
bool savegame_update(offset, data[]):
    if savedata.size() < offset + data.size(): return false  // no write
    copy data into savedata at offset, in place, same length
    break_down(savedata)          // re-slice every field of section 1.2
    return true
```

- Writes are in-place and fixed-width; the buffer length never changes
  during editing. `save_file` ignores the return values; the C++ port
  should check them and abort the save (without touching the file) if
  any returns false, which can only happen if an offset was computed
  out of range, i.e. the load should already have failed per section 6.
- The single-byte overload `savegame_update(offset, byte)` is buggy
  upstream: it checks `savedata.size() < offset + 2` and writes the
  same byte at both `offset` and `offset + 1`. It has no caller in
  `save_file`. Do not port it and do not use an equivalent.
- Final write, raw mode: first `make_backup(file)` (copy the original
  file into a `backups` folder next to the app, under its bare file
  name, overwriting). Then truncate/create the original path and write
  the entire mutated buffer in one write: same length as loaded, no
  header changes, no trailer, no padding, no STFS step, no
  rehash/resign. The NRO equivalent: write a backup copy first (the
  exact backup location is an NRO product decision, but a backup before
  overwrite is part of the verified raw-mode behaviour), then overwrite
  `savegame.dat` with the full buffer.

---

## 5. The Pimp-Boy prompt (Offsets.cs, fid_array(), around line 464)

What the C# does, exactly:

```
if XtraMessageBox.Show("Are you currently using the Pimp-Boy?",
                       "Pimp-Boy?", YesNo) == DialogResult.Yes:
    // find 0x0011BACB (pimpboy)
    for x = 0 .. fid_arr.Length - 1:
        if fid_arr[x] == 0x0011BACB: return x
else:
    // find 0x00015038 (pipboy)
    for x = 0 .. fid_arr.Length - 1:
        if fid_arr[x] == 0x00015038: return x
return 0
```

Facts:

- The prompt fires unconditionally, once per load, during
  `set_inv_offsets` (step 7 of section 2), because `fid_array()` is
  called exactly once, to build the inventory end-anchor pattern of
  section 2.7. It is not triggered by detecting either item anywhere;
  the user's answer alone selects the branch. Any result other than
  Yes (No, or a dismissed dialog) takes the else branch.
- Yes branch (Pimp-Boy): search the FormID array of section 2.7 for
  the value `0x0011BACB` and return the first index whose entry equals
  it.
- No branch (normal Pip-Boy): search for the value `0x00015038` and
  return the first matching index.
- If the selected FormID is absent, both branches fall through and
  `fid_array()` returns 0, silently. The inventory end-anchor then
  becomes `7C 00 00 00 7C`, which will match unrelated data or nothing.
- The branch is the only place the answer changes anything: it changes
  the returned index, which changes the 5-byte anchor pattern `noff`,
  which changes `pinv_end` and everything derived from it
  (`pinv_start`, and indirectly the inventory slice bounds).

What the C++ port must implement: the No branch, hardcoded. The
verified harness stubbed `XtraMessageBox.Show` to always return
`DialogResult.No` (see `/tmp/harness/src/Stubs.cs`), so the verified
decode of section 8 was produced with:

```
idx = first x with fid_arr[x] == 0x00015038; if none, idx = 0
```

The NRO has no dialog at load and must not prompt and must not
auto-detect the Pimp-Boy: use FormID `0x00015038` (normal Pip-Boy).
Implementing the Yes branch (`0x0011BACB`) would produce a different
`pinv_end` on saves whose FormID table contains both items and would
not match the verified harness. If Pimp-Boy support is ever wanted, it
must be an explicit user setting that switches the searched FormID to
`0x0011BACB`, defaulting to `0x00015038`.

---

## 6. Failure conditions: reject the load, never write

The C# has almost no validation: the filename constructor of
`OffsetsClass` swallows every exception and returns a partially
initialised object, and no search result is ever checked. The fork's
`load_file` wraps construction of `OffsetsClass` and `Savegame` in a
try/catch and returns false if `Savegame` construction throws, and it
only commits the new state after a successful parse. The C++ port
must follow the fork's outer contract, strictly: any condition below
makes the load function return false with an error string, discards
the partially built object, keeps any previously loaded save, and
guarantees no write path is reachable for the rejected file.

| # | Condition (where it occurs in C#) | C# behaviour | Required C++ behaviour |
|---|---|---|---|
| F1 | File shorter than 11 bytes, or first 11 bytes not `FO3SAVEGAME` (load_file detection; harness cases: empty, plain text, `CONX`, 10-byte `FO3SAVEGA` all rejected) | load_file returns false before parsing | return false, error "not a raw Fallout NV save" |
| F2 | No `0xFF` byte anywhere (break_down header scan runs off the end) | IndexOutOfRangeException during Savegame construction; load_file catches, returns false | return false, error "header terminator 0xFF not found" |
| F3 | Fewer than 9 pipe bytes in the file (set_level_offset) | IndexOutOfRangeException; swallowed inside OffsetsClass filename ctor, then downstream slices throw or read garbage | return false, error "header malformed: fewer than 9 delimiters" |
| F4 | 6th or 7th pipe not within the first 500 bytes (get_name) | slice length zero/negative/garbage; BytePeice throws or name is wrong, failing later at F5 | return false, error "player name not found in first 500 bytes" |
| F5 | Player name occurs fewer than 2 times in the file (set_name_offsets indexes occurrences[1]) | ArgumentOutOfRangeException, swallowed as in F3 | return false, error "player name occurs fewer than 2 times" |
| F6 | Stat anchor pattern `7C F4 0F 49 40 7C` not found (set_statstart) | ByteSearchFirst returns 0 (XLib miss value, section 3.5); statstart becomes 0 and every stat offset goes negative or wrong; later BytePeice with a negative start throws | Detect the miss explicitly (verify a real match at the returned position, and that the position is not the ambiguous 0 unless a match truly starts at 0); return false, error "stat block anchor not found" |
| F7 | Load-order pattern HDRPAT not found (set_load_offsets, set_fid_offests) | Search returns 0; `head - 1` becomes -1; BytePeice with negative start throws | Detect the miss as in F6; return false, error "FalloutNV.esm load-order anchor not found" |
| F8 | The pipe walk of section 2.6 step 3 runs off the end (corrupt addon count byte at head - 1, value up to 255, demanding up to 511 pipes) | IndexOutOfRangeException, swallowed as in F3 | Bounds-check the walk; return false, error "load-order section truncated" |
| F9 | formid_size value out of range: formid_size + 4 beyond end of file, or identifiers negative, or formid_end beyond end of file (set_fid_offests, break_down slice) | BitConverter.ToInt32 at formid_size throws if out of range; a huge identifiers value makes the break_down slice length negative or the BytePeice length negative, which throws | Validate `0 <= formid_size`, `formid_size + 4 <= H`, `identifiers >= 0`, `formid_end <= H`; return false, error "FormID table out of range" |
| F10 | Header split produces fewer than 14 parts (read_header indexes parts[13]) | IndexOutOfRangeException during Savegame construction; load_file returns false | return false, error "header malformed: fewer than 14 fields" |
| F11 | Inventory scan reads past EOF: the fitem scan probes data[x+4] and data[x+9] (set_inv_offsets), or pinv_end is the miss value 0 and the reverse search start is invalid (section 3.5 start rules) | IndexOutOfRangeException in the scan; or ByteSearchFirstReverse throws for an out-of-range start | Bounds-check every probe; validate `pinv_end` is a real match position and `0 < pinv_start` inputs satisfy section 3.5 before calling; return false, error "inventory section not found" |
| F12 | Any computed field offset out of range for its width at read time (negative, or offset + width beyond the zero-padded region the editor is willing to accept) | BytePeice zero-pads silently (section 3.1), so the C# can present zeroed fields instead of failing | For the NRO: if any offset of sections 2.5, 2.8, 2.9 is negative or `offset + 4 > H` (offset + 1 for SPECIAL), return false, error "stat offset out of range". This is deliberately stricter than the C# zero-padding; a save that needs zero-padding to parse is not a valid FNV save for the editor |
| F13 | Any savegame_update during save would not fit (`offset + len > H`) | savegame_update returns false and that one write is silently skipped by save_file | Abort the whole save, leave the file untouched, return false with an error. Never produce a partially edited file |

Not a load failure: the SPECIAL sanity gate in `load_stats`. After a
successful parse, if any of the seven SPECIAL values (each decoded as
in section 7.2) is greater than 10, the C# warns that SPECIAL data
looks corrupt; on OK it continues with SPECIAL editing disabled, and
only if the dialog itself is dismissed the other way does the app
exit. NRO behaviour: accept the load, set a `special_corrupt` flag,
show the values read-only, and disable SPECIAL editing (block 1 of
section 4 is skipped). All other fields remain editable. The verified
fixture has all SPECIAL values equal to 10 and does not trip this
gate.

Also note: padding the file with trailing zero bytes up to a multiple
of 0x1000 changes no parsed value (harness test 3), because every
offset is anchored from the front of the file and the FormID extent is
count-based. The port neither needs nor should add any padding on save.

---

## 7. Display and read model

For every value the UI shows: the exact C# read expression (from
`Savegame.break_down` slicing plus `Fallout3VE.load_stats` /
`load_skills` conversion) and the C++ equivalent. All slices are taken
from the current in-memory buffer, and `break_down` re-slices after
every write, so a C++ model that reads directly from the buffer at the
frozen offsets is equivalent.

Display truncation rule, applies to every float field below: the C#
assigns `(int)` of the decoded float to the numeric control, i.e.
truncation toward zero of the float32 value. That truncation is a UI
artefact. The C++ model must store and write back the float32 (subject
to the text round-trip note of section 4.2), and truncate only for
display if it mirrors the WinForms controls. One exception to keep in
mind: for the fixture XP value of section 8, casting -2.42700122E+24
to a 32-bit int in .NET is overflow behaviour with no meaningful
result; the stored float, not the displayed int, is the ground truth.

### 7.1 Header summary fields

| Value | C# offset field / source | Size | C# read expression | C++ equivalent |
|---|---|---|---|---|
| Name | header split parts[6] | variable | `Encoding.ASCII.GetString(savegame_player_name)` | the raw field bytes as a string (section 1.3) |
| Location | header split parts[11] | variable | `Encoding.ASCII.GetString(savegame_player_location)` | same |
| Karma string | header split parts[8] | variable | `Encoding.ASCII.GetString(savegame_player_karma)` | same; distinct from numeric karma below |
| Playtime | header split parts[13] | variable | `Encoding.ASCII.GetString(savegame_player_time)` | same |
| Level | header split parts[9] | 4 bytes binary | `Conv.ToInt32(savegame_player_level, false)` | LE int32 decode of the 4 field bytes (section 3.3 general form) |
| DLC count and list | `load_seq` (section 1.4) | variable | `savegame.load_seq.Length` and the entries | size and entries of the parsed load sequence |

### 7.2 SPECIAL (7 values)

Read slice for each: `BytePeice(data, special_*, 1)`, 1 byte, at the
consecutive offsets of section 2.5.

| Value | C# offset field | Size | C# read expression | C++ equivalent |
|---|---|---|---|---|
| Strength | `special_str` | 1 | `Conv.ToInt16(savegame_special_str, true)` | `data[special_str]` as unsigned byte (flag is a no-op at width 1) |
| Perception | `special_per` | 1 | `Conv.ToInt16(savegame_special_per, true)` | `data[special_per]` |
| Endurance | `special_end` | 1 | `Conv.ToInt16(savegame_special_end, true)` | `data[special_end]` |
| Charisma | `special_cha` | 1 | `Conv.ToInt16(savegame_special_cha, true)` | `data[special_cha]` |
| Intelligence | `special_int` | 1 | `Conv.ToInt16(savegame_special_int, true)` | `data[special_int]` |
| Agility | `special_agi` | 1 | `Conv.ToInt16(savegame_special_agi, true)` | `data[special_agi]` |
| Luck | `special_luc` | 1 | `Conv.ToInt16(savegame_special_luc, true)` | `data[special_luc]` |

The contiguous block is also exposed as `savegame_psepcial` (sic):
`BytePeice(data, special_str, 7)`. Write encoding: section 4.1.

### 7.3 Skills (13 values)

Read slice for each: `BytePeice(data, <offset>, 4)`. C# read expression
for every skill, from `load_skills`:
`(int)Conv.ToSingle(savegame_player_<skill>, false)`, i.e. LE float32
bit reinterpretation, then int truncation for display. C++ equivalent:
`memcpy` 4 bytes at the offset into a `float` (LE host) or assemble LE
explicitly; keep the float as the value.

| Value | C# offset field | C# Savegame property | Size | Read encoding | Write encoding |
|---|---|---|---|---|---|
| Barter | `barter` | `savegame_player_barter` | 4 | LE float32 | LE float32 (section 4.2) |
| Energy Weapons | `eweapons` | `savegame_player_eweapons` | 4 | LE float32 | LE float32 |
| Explosives | `explo` | `savegame_player_explo` | 4 | LE float32 | LE float32 |
| Guns | `guns` | `savegame_player_guns` | 4 | LE float32 | LE float32 |
| Lockpick | `lockpick` | `savegame_player_lockpick` | 4 | LE float32 | LE float32 |
| Medicine | `medicine` | `savegame_player_medicine` | 4 | LE float32 | LE float32 |
| Melee Weapons | `melee` | `savegame_player_melee` | 4 | LE float32 | LE float32 |
| Repair | `repair` | `savegame_player_repair` | 4 | LE float32 | LE float32 |
| Science | `science` | `savegame_player_science` | 4 | LE float32 | LE float32 |
| Sneak | `sneak` | `savegame_player_sneak` | 4 | LE float32 | LE float32 |
| Speech | `speech` | `savegame_player_speech` | 4 | LE float32 | LE float32 |
| Survival | `survival` | `savegame_player_survival` | 4 | LE float32 | LE float32 |
| Unarmed | `unarmed` | `savegame_player_unarmed` | 4 | LE float32 | LE float32 |

### 7.4 XP and extra stats (15 values)

Read slice for each: `BytePeice(data, <offset>, 4)`. C# read expression
for every row, from `load_stats`:
`(int)BitConverter.ToSingle(savegame_player_<x>, 0)`, i.e. LE float32,
then int truncation for display. XP has no length guard in the C#; the
other 14 are each guarded by `if (property.Length > 0)`, which is
always true for a 4-byte BytePeice result, so the guard never actually
skips anything. C++ equivalent for all rows: LE float32 at the offset.

| Value | C# offset field | C# Savegame property | Size | Read encoding | Write encoding |
|---|---|---|---|---|---|
| XP | `experiance` | `savegame_player_exp` | 4 | LE float32 via BitConverter.ToSingle | LE float32 (section 4.4) |
| Carry weight | `cweight` | `savegame_player_weight` | 4 | LE float32 | LE float32 (section 4.3) |
| Health | `health` | `savegame_player_hp` | 4 | LE float32 | LE float32 |
| Action points | `actionpoints` | `savegame_player_ap` | 4 | LE float32 | LE float32 |
| Damage resistance | `damage_res` | `savegame_player_dmg` | 4 | LE float32 | LE float32 |
| Karma (numeric) | `karma` | `savegame_player_karma_num` | 4 | LE float32 | LE float32 |
| Radiation resistance | `rad_resist` | `savegame_player_radres` | 4 | LE float32 | LE float32 |
| Speed multiplier | `player_speed` | `savegame_player_speed` | 4 | LE float32 | LE float32 |
| Crit chance | `crit` | `savegame_player_crit` | 4 | LE float32 | LE float32 |
| Reload speed | `player_reload` | `savegame_player_reload` | 4 | LE float32 | LE float32 |
| Throw distance | `player_throw` | `savegame_player_throw` | 4 | LE float32 | LE float32 |
| Player size | `player_size` | `savegame_player_size` | 4 | LE float32 | LE float32 |
| H2O | `player_h20` | `savegame_player_h20` | 4 | LE float32 | LE float32 |
| Sleep | `player_sleep` | `savegame_player_sleep` | 4 | LE float32 | LE float32 |
| Damage threshold | `player_damagetol` | `savegame_player_dmgt` | 4 | LE float32 | LE float32 |

Remember the overlap of section 2.8 when presenting XP and numeric
karma together: after any write to one, re-read the other from the
buffer before displaying it, exactly as the C# does via `break_down`.

---

## 8. Expected fixture decode (verified harness, /tmp/harness/output.txt)

Fixture: the real raw `savegame.dat` used by the verified C# harness,
length 1802529 bytes. The harness parsed it with the Pimp-Boy stub
answering No (section 5). The C++ harness must assert these values
byte-identically; they are the acceptance test for sections 1 to 3.

Detection (harness test 1): the fixture detects as RAW. Synthetic
cases: `CON ` prefix detects as STFS, `LIVE` as STFS, plain text as
REJECT, empty file as REJECT, `CONX` as REJECT, a 10-byte file
containing only `FO3SAVEGA` as REJECT.

Parse (harness test 2), verbatim values:

| Field | Expected value |
|---|---|
| name | `Truth MerKs` |
| location | `Goodsprings Home` |
| karma string | `Drifter` |
| time (playtime) | `000.17.36` |
| level, raw field bytes | `01 00 00 00` (the harness `level_ascii` line shows the first byte as a control character; that is the binary field of section 1.3, not text) |
| level, `Conv.ToInt32(bytes, false)` | `1` |
| SPECIAL Strength | byte 10, Conv.ToInt16(..., true) = 10 |
| SPECIAL Perception | byte 10, Conv.ToInt16 = 10 |
| SPECIAL Endurance | byte 10, Conv.ToInt16 = 10 |
| SPECIAL Charisma | byte 10, Conv.ToInt16 = 10 |
| SPECIAL Intelligence | byte 10, Conv.ToInt16 = 10 |
| SPECIAL Agility | byte 10, Conv.ToInt16 = 10 |
| SPECIAL Luck | byte 10, Conv.ToInt16 = 10 |
| experiance offset | `0x6D1A4` (446884) |
| XP bytes at experiance offset | `00-7C-00-E8` |
| XP float, LE decode | `-2.42700122E+24` |

Derived cross-check (arithmetic, not a separate harness print):
statstart = experiance + 0x2AC = 0x6D450. All other stat and skill
offsets follow from sections 2.8 and 2.9.

The harness printed no skill values and no extra-stat values other
than XP and SPECIAL: its print function (`/tmp/harness/src/Main.cs`,
`PrintSave`) outputs only name, location, level, karma string, time,
the seven SPECIAL values, XP and the experiance offset. There are
therefore no harness fixture values to assert for the 13 skills or the
14 extra stats; assert them only through offset arithmetic against
statstart and through round-trip tests, not through invented expected
values.

Known anomaly, recorded verbatim as required: the XP offset decodes to
an implausible float on this fixture. The harness line is:

```
xp_float=-2.42700122E+24
```

with `xp_bytes=00-7C-00-E8`. This is upstream behaviour in both C#
modes (the raw fork and the original STFS path decode the same bytes
the same way), caused by the field layout of section 2.8: the 4 bytes
at the XP offset contain the 0x7C delimiter byte and overlap the
numeric karma field. The C++ harness must assert this exact float (bit
pattern 0xE8007C00) and these exact bytes. Do not assert plausibility,
do not clamp, and do not "fix" the offset: byte-identical decode with
the C# is the requirement, and a C++ build that reports a plausible XP
for this fixture has a bug by definition.

Padding (harness test 3): the fixture padded with zero bytes to
1806336 bytes (the next multiple of 0x1000; 3807 pad bytes) parses to
values identical to the unpadded parse in every printed field,
including the same experiance offset 0x6D1A4 and the same XP float.

Round-trip (harness test 4): writing XP 123456.0f through
`savegame_update(experiance, BitConverter.GetBytes(123456f))` returns
true and produces:

| Fact | Expected value |
|---|---|
| new XP bytes written at 0x6D1A4 | `00-20-F1-47` |
| reloaded XP float | `123456` |
| file length after write | 1802529 (unchanged) |
| differing bytes vs original | exactly 3 |
| differing offsets | `0x6D1A5 (446885), 0x6D1A6 (446886), 0x6D1A7 (446887)` |
| differing range | `0x6D1A5-0x6D1A7` (byte 0x6D1A4 was already 0x00 in both encodings) |
| name after round-trip | unchanged (`Truth MerKs`) |
| detection on round-tripped file (test 5) | RAW |

Side effect to expect, not a failure: because of the section 2.8
overlap, this XP write also changed bytes 1 to 3 of the numeric karma
field. A C++ byte-compare test must expect exactly the 3 differing
bytes above and no others.

---

## 9. Open questions / disagreements with web specs

The C# source wins each disagreement below, with XLib behaviour settled
by the empirical verification recorded in conv-spec.md where the C#
source alone cannot speak (XLib is binary-only). The implementer
should follow this spec, not the web specs, on every point listed.

1. Search miss value. offsets-spec.md section 2.2 assumed
   `ByteSearchFirst` returns -1 on a miss ("the conventional XLib
   behaviour") and built its failure discussion on that assumption.
   Wrong: IL disassembly and probes in conv-spec.md section 4 prove
   every XLib search returns 0 on a miss. Sections 3.5 and 6 of this
   spec use 0 and add explicit miss detection where the C# has none.
2. Search bounds. offsets-spec.md described the searches as plain
   "lowest index at or after start" scans with no boundary caveat.
   Incomplete in a load-bearing way: conv-spec.md proves the forward
   scans never check position `H - N` (a match flush with EOF is
   missed) and the reverse scan never checks positions at or below
   `N`, and that `ByteSearchFirstReverse` with start 0 throws. All
   three facts are normative in section 3.5.
3. Conv endianness flag. offsets-spec.md section 2.8 left the
   `Conv.ToInt32(..., false)` endianness explicitly unsettled and
   advised verifying against a fixture, leaning LE. fields-spec.md
   section 0.2 and conv-spec.md section 2 settle it empirically
   against the shipped DLL: the bool is a BigEndian flag, `false` is
   LE, `true` is BE (whole-array reversal, then LE load). This spec
   adopts the settled version, including the undersized-array
   zero-padding that the SPECIAL, addon-count and level reads depend
   on. No fixture-dependent guessing remains.
4. BytePeice overrun behaviour. offsets-spec.md section 2.1 described
   BytePeice as a plain slice copy. Incomplete: conv-spec.md section 5
   proves overrun is zero-padded to the full requested length and
   start beyond EOF yields an all-zero array. Section 3.1 is
   normative. (Section 6 item F12 deliberately makes the NRO stricter
   than this at field-read time; the helper itself must still
   zero-pad, because break_down slices such as the FormID table rely
   on exact lengths.)
5. get_name pipe positions. fields-spec.md section 0.3 item 2 says
   `start` is "the position of the 5th pipe" and `stop` "the position
   of the 6th pipe", with the +2 and -1 skipping a 2-byte length
   prefix after the 5th pipe. That misstates the loop: `start` and
   `stop` are reassigned on every iteration while the count holds, so
   they end as the bytes just before the 6th and 7th pipes
   respectively, and the extracted bytes are exactly header split
   field 6 with no length prefix involved. offsets-spec.md section
   5.2 has the correct net effect. Section 2.2 of this spec follows
   the C# loop and the offsets-spec reading.
6. Stat anchor float value. fields-spec.md section 0.3 item 5 calls
   the anchor bytes `F4 0F 49 40` the LE float bytes of "3.13...".
   Wrong value: those bytes are the LE float32 bit pattern of pi,
   approx. 3.1415927, as offsets-spec.md section 6.1 states. The byte
   pattern itself, which is all the algorithm uses, is identical in
   both specs and in the C#; only the prose value differed.
7. MiscFunctions premise. The task brief grouped ByteFunctions with
   MiscFunctions.cs. As recorded at the top of this spec,
   MiscFunctions.cs contains only `MFunctions.valid_file_header` and
   `MFunctions.tokenize`, neither called by the parser. ByteFunctions
   and Conv are XLib.dll members. No web spec made this error; it is
   flagged here so the implementer does not look for helper source in
   the wrong file.
8. offsets-spec.md section 6.1 describes the stat anchor pattern's
   float as pi and section 5.1's level discussion is consistent with
   this spec; no disagreement there. fields-spec.md's fixture numbers
   for the FormID table (section 2.6 cross-check) and for the header
   0xFF position (section 1.2 note) are adopted as reported fixture
   facts; they are consistent with the C# arithmetic but were not
   independently re-derived from the fixture bytes for this spec.

Open questions: none that block implementation. Two deliberate product
decisions for the NRO, already decided above and recorded here so they
are not re-litigated: the Pimp-Boy branch is hardcoded to the No
branch (section 5), and the negative-XP adjustment, if wanted at all,
lives in the UI layer, not the writer (section 4.4).
