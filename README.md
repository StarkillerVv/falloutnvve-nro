# FalloutNV VE for FNV-NX

An on-console save editor for raw Fallout: New Vegas saves from the FNV-NX
Switch port. It is a port of the FalloutNV VE editor's raw mode to a Switch
homebrew NRO. Experimental.

## Credit and license

Based on FalloutNV VE by Joseph Newing (synmuffin). The C# fork with raw
savegame.dat support is at https://github.com/StarkillerVv/falloutnvve
(branch raw-mode).

The original license is BSD-style with a non-commercial clause and is
preserved: attribution is retained and no commercial use is permitted.
This NRO port follows the same terms.

## Install

Copy `FalloutNVVE.nro` to the `/switch` folder on the SD card and launch
it from the Homebrew Menu. No other files are needed. The item name
database is built in.

## Use

The editor looks for saves under `/switch/fnv-nx/renut/` on the SD card,
the FNV-NX save layout (title folder 425307E0). Pick a save from the list.

It only accepts raw saves with the FO3SAVEGAME header and refuses
anything else without touching it. The character summary is shown before
editing.

## What you can edit

- SPECIAL: all 7 attributes
- All 13 skills
- XP, carry weight, HP, AP
- Damage resistance, rad resistance, damage threshold
- Karma, crit chance, speed, reload speed, throw distance
- Player size, H2O, sleep
- Inventory item quantities, including bottle caps
- Item condition, where the save records it
- Adding an item to the inventory, from the "Add an item" row

Character level, name and load order are not editable, the same as the
desktop editor.

Adding an item has the same limits as the web editor's insertion.
Only simple consumables (database type ALCH) can be added, and only
ones already registered in the save's own FormID table: no new FormID
entries are ever created. The item must not already be in the
inventory, and the inventory must contain a simple consumable record
the new record can be cloned from. One item is added at a time, at
quantity 1, at the end of the inventory; raise its quantity with the
normal quantity editing afterwards. The list in the editor shows
exactly the items eligible for the loaded save, and says why when
none are.

One exception, also the same as the desktop editor: if a save's SPECIAL
values are outside the normal 1 to 10 range, SPECIAL editing is locked
for that save. Everything else stays editable.

## Backup behaviour

Before writing, the original save is copied next to itself as
`<name>.bak`. If earlier backups exist, the next names are `.bak1`,
`.bak2`, and so on.

The edited save keeps the exact same file size, except that each
added item grows it by the 11 bytes of the new record. Adding an item
runs a full verification of the grown save before anything is
committed, and a failed check leaves the save untouched. If anything
fails to parse, nothing is written.

## Controls

- D-Pad: move and adjust
- X / Y: larger steps
- A: select / confirm
- B: go back
- Plus (+): exit (from the save picker)

## Warning

Experimental. Use at your own risk, and keep your own backup of
important saves outside the SD card too.

The editor was verified against the editor's parser test suite on a real
save file, but the final test is loading the edited save in FNV-NX on
your own console.
