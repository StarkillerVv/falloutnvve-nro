// FalloutNVVE: a Fallout: New Vegas save editor for FNV-NX, running
// entirely on the console. It edits the raw FO3SAVEGAME save image
// (savegame.dat) that FNV-NX loads directly.
//
// The UI is a plain libnx console UI in the style of the FNV-NX
// installer (fnv-patcher): printf + consoleUpdate, PadState input, and
// svcSleepThread pacing. All parsing and writing rules live in the
// portable core in fnv_save.h; this file only browses saves, edits the
// decoded values, and writes the file back (with a backup first).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>

#include <switch.h>

#include "fnv_save.h"

namespace {

const char* const kSaveRoot = "sdmc:/switch/fnv-nx/renut";
const int kPickerVisible = 26;
const int kEditVisible = 16;

// ------------------------------------------------------------ print utils

// Redraws a whole screen at once (ANSI clear + home, then the text).
void drawScreen(const std::string& text) {
    std::printf("\x1b[2J\x1b[H%s", text.c_str());
    consoleUpdate(NULL);
}

std::string displayPath(const std::string& path) {
    const std::string prefix = "sdmc:";
    if (path.compare(0, prefix.size(), prefix) == 0) return path.substr(prefix.size());
    return path;
}

std::string baseName(const std::string& path) {
    size_t pos = path.find_last_of('/');
    if (pos == std::string::npos) return path;
    return path.substr(pos + 1);
}

// Waits for any button press (used by the simple message screens). The
// press that led here is drained first, so one press never skips two
// screens.
uint64_t waitForButton() {
    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    bool drained = false;
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (!drained) {
            if (padGetButtons(&pad) == 0) drained = true;
            consoleUpdate(NULL);
            svcSleepThread(10000000ULL);  // 10 ms
            continue;
        }
        uint64_t down = padGetButtonsDown(&pad);
        if (down) return down;
        consoleUpdate(NULL);
        svcSleepThread(10000000ULL);  // 10 ms
    }
    return 0;
}

void showMessage(const std::string& line1, const std::string& line2) {
    std::string text;
    text += "FalloutNV VE - FNV-NX raw save editor\n";
    text += "Experimental. A backup is made before every save.\n\n";
    text += line1 + "\n";
    if (!line2.empty()) text += line2 + "\n";
    text += "\nPress any button to continue.\n";
    drawScreen(text);
    waitForButton();
}

// -------------------------------------------------------------- file utils

std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (a.back() == '/') return a + b;
    return a + "/" + b;
}

bool pathExists(const std::string& path) {
    struct stat st;
    return ::stat(path.c_str(), &st) == 0;
}

bool readFile(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        out.insert(out.end(), buf, buf + n);
    bool ok = std::ferror(f) == 0;
    std::fclose(f);
    return ok;
}

// Truncate + write, verifying the full size landed.
bool writeFile(const std::string& path, const uint8_t* data, size_t size) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    bool ok = size == 0 || std::fwrite(data, 1, size, f) == size;
    if (std::fclose(f) != 0) ok = false;
    if (!ok) return false;
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 &&
           static_cast<size_t>(st.st_size) == size;
}

// Recursive scan for regular files under dir, skipping our own backups
// (any file whose name contains ".bak").
void scanSaves(const std::string& dir, std::vector<std::string>& out) {
    DIR* d = ::opendir(dir.c_str());
    if (!d) return;
    while (struct dirent* entry = ::readdir(d)) {
        std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        std::string full = joinPath(dir, name);
        struct stat st;
        if (::stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scanSaves(full, out);
        } else if (S_ISREG(st.st_mode)) {
            if (name.find(".bak") == std::string::npos) out.push_back(full);
        }
    }
    ::closedir(d);
}

std::vector<std::string> findSaves() {
    std::vector<std::string> out;
    scanSaves(kSaveRoot, out);
    std::sort(out.begin(), out.end());
    return out;
}

// ------------------------------------------------------------ input repeat

// Turns held D-pad directions into repeated presses: the first press
// fires at once, then repeats after a 400 ms delay every 80 ms.
struct DirectionRepeat {
    uint64_t button = 0;
    int frames = 0;

    // Returns the direction bit (if any) that should act this frame.
    uint64_t poll(uint64_t down, uint64_t held) {
        const uint64_t kDirs = HidNpadButton_Up | HidNpadButton_Down |
                               HidNpadButton_Left | HidNpadButton_Right;
        uint64_t pressed = down & kDirs;
        if (pressed) {
            button = pressed;
            frames = 0;
            return pressed;
        }
        if (button && (held & button)) {
            frames++;
            if (frames == 40 || (frames > 40 && (frames - 40) % 8 == 0))
                return button;
            return 0;
        }
        button = 0;
        frames = 0;
        return 0;
    }
};

// -------------------------------------------------------------- formatting

std::string formatFloat(float v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(v));
    std::string s = buf;
    if (s.find('.') != std::string::npos) {
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
    }
    if (s.empty() || s == "-0") s = "0";
    return s;
}

std::string formatInt(float v) {
    return std::to_string(static_cast<long long>(std::llround(v)));
}

// ------------------------------------------------------------------- rows

enum class RowKind {
    Header,
    Special,
    Skill,
    Stat,
    Inventory,
    AddItem,
    Save,
    Discard
};

struct Row {
    RowKind kind;
    std::string label;   // header text, stat label, or action text
    int index = 0;       // SPECIAL / skill / inventory index
    float* stat = nullptr;  // Stat rows only
    bool isXp = false;
    bool clampNonNegative = false;
};

std::vector<Row> buildRows(fnv::SaveEditor& ed) {
    std::vector<Row> rows;
    auto header = [&](const char* text) {
        Row r;
        r.kind = RowKind::Header;
        r.label = text;
        rows.push_back(r);
    };
    auto stat = [&](const char* label, float* ptr, bool isXp, bool clampNN) {
        Row r;
        r.kind = RowKind::Stat;
        r.label = label;
        r.stat = ptr;
        r.isXp = isXp;
        r.clampNonNegative = clampNN;
        rows.push_back(r);
    };

    if (!ed.specialLocked()) {
        header("-- SPECIAL --");
        for (int i = 0; i < 7; i++) {
            Row r;
            r.kind = RowKind::Special;
            r.index = i;
            rows.push_back(r);
        }
    }
    header("-- Skills --");
    for (int i = 0; i < 13; i++) {
        Row r;
        r.kind = RowKind::Skill;
        r.index = i;
        rows.push_back(r);
    }
    header("-- Stats --");
    stat("XP", &ed.xp, true, true);
    stat("Carry Weight", &ed.carryWeight, false, true);
    stat("HP", &ed.health, false, true);
    stat("AP", &ed.actionPoints, false, true);
    stat("Damage Resist", &ed.damageResist, false, false);
    stat("Rad Resist", &ed.radResist, false, false);
    stat("Karma", &ed.karmaValue, false, false);
    stat("Crit Chance", &ed.crit, false, false);
    stat("Speed Mult", &ed.speed, false, false);
    stat("Reload Speed", &ed.reload, false, false);
    stat("Throw Distance", &ed.throwDist, false, false);
    stat("Player Size", &ed.playerSize, false, false);
    stat("H2O", &ed.h2o, false, false);
    stat("Sleep", &ed.sleep, false, false);
    stat("Damage Threshold", &ed.damageTol, false, false);

    if (ed.inventoryOk()) {
        header("-- Inventory --");
        for (size_t i = 0; i < ed.inventory().size(); i++) {
            Row r;
            r.kind = RowKind::Inventory;
            r.index = static_cast<int>(i);
            rows.push_back(r);
        }
        Row r;
        r.kind = RowKind::AddItem;
        r.label = "Add an item";
        rows.push_back(r);
    }
    {
        Row r;
        r.kind = RowKind::Save;
        r.label = "Save changes and write file";
        rows.push_back(r);
    }
    {
        Row r;
        r.kind = RowKind::Discard;
        r.label = "Discard and back";
        rows.push_back(r);
    }
    return rows;
}

std::string rowText(const Row& r, const fnv::SaveEditor& ed, bool invConditionMode) {
    char buf[256];
    switch (r.kind) {
        case RowKind::Header:
        case RowKind::AddItem:
        case RowKind::Save:
        case RowKind::Discard:
            return r.label;
        case RowKind::Special:
            std::snprintf(buf, sizeof(buf), "%s: %d", fnv::kSpecialNames[r.index],
                          ed.special[r.index]);
            return buf;
        case RowKind::Skill:
            std::snprintf(buf, sizeof(buf), "%s: %s", fnv::kSkillNames[r.index],
                          formatInt(ed.skills[r.index]).c_str());
            return buf;
        case RowKind::Stat:
            return r.label + ": " + formatFloat(*r.stat);
        case RowKind::Inventory: {
            const fnv::InvItem& item = ed.inventory()[static_cast<size_t>(r.index)];
            const char* name = fnv::itemName(item.fid);
            std::string base;
            if (name) {
                base = name;
            } else {
                std::snprintf(buf, sizeof(buf), "Item %08X",
                              static_cast<unsigned>(item.fid));
                base = buf;
            }
            std::string s = base + "  Qty: " + std::to_string(item.qty);
            if (item.hasCondition) {
                s += "  Cond: " + formatFloat(item.condition);
                s += invConditionMode ? "  [editing: Condition]" : "  [editing: Qty]";
            }
            return s;
        }
    }
    return "";
}

void adjustRow(const Row& r, fnv::SaveEditor& ed, int dir, bool large,
               bool invConditionMode) {
    if (dir == 0) return;
    switch (r.kind) {
        case RowKind::Special: {
            int delta = dir * (large ? 10 : 1);
            int v = ed.special[r.index] + delta;
            ed.special[r.index] = std::max(1, std::min(10, v));
            break;
        }
        case RowKind::Skill: {
            int delta = dir * (large ? 10 : 1);
            long long v = std::llround(ed.skills[r.index]) + delta;
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            ed.skills[r.index] = static_cast<float>(v);
            break;
        }
        case RowKind::Stat: {
            float step;
            if (r.isXp)
                step = large ? 1000.0f : 100.0f;
            else
                step = large ? 10.0f : 1.0f;
            float v = *r.stat + static_cast<float>(dir) * step;
            if ((r.isXp || r.clampNonNegative) && v < 0.0f) v = 0.0f;
            *r.stat = v;
            break;
        }
        case RowKind::Inventory: {
            const fnv::InvItem& item = ed.inventory()[static_cast<size_t>(r.index)];
            if (invConditionMode && item.hasCondition) {
                float v = item.condition + static_cast<float>(dir) * (large ? 10.0f : 1.0f);
                if (v < 0.0f) v = 0.0f;
                if (v > 100.0f) v = 100.0f;
                ed.setItemCondition(static_cast<size_t>(r.index), v);
            } else {
                long long delta = dir * (large ? 100LL : 1LL);
                long long v = static_cast<long long>(item.qty) + delta;
                if (v < 0) v = 0;
                if (v > 999999999LL) v = 999999999LL;
                ed.setItemQty(static_cast<size_t>(r.index), static_cast<int32_t>(v));
            }
            break;
        }
        default:
            break;
    }
}

// -------------------------------------------------------------- save picker

enum class PickerResult { Selected, Exit };

PickerResult runPicker(PadState& pad, const std::vector<std::string>& saves,
                       int& selected) {
    int sel = 0;
    int top = 0;
    DirectionRepeat repeat;
    bool dirty = true;
    while (appletMainLoop()) {
        padUpdate(&pad);
        uint64_t down = padGetButtonsDown(&pad);
        uint64_t held = padGetButtons(&pad);
        uint64_t dirs = repeat.poll(down, held);

        if (down & (HidNpadButton_B | HidNpadButton_Plus)) return PickerResult::Exit;
        if (down & HidNpadButton_A) {
            selected = sel;
            return PickerResult::Selected;
        }
        if ((dirs & HidNpadButton_Up) && sel > 0) {
            sel--;
            dirty = true;
        }
        if ((dirs & HidNpadButton_Down) && sel + 1 < static_cast<int>(saves.size())) {
            sel++;
            dirty = true;
        }
        if (sel < top) top = sel;
        if (sel >= top + kPickerVisible) top = sel - kPickerVisible + 1;

        if (dirty) {
            std::string text;
            text += "FalloutNV VE - FNV-NX raw save editor\n";
            text += "Experimental. A backup is made before every save.\n\n";
            text += "Select a save:\n";
            int end = std::min(static_cast<int>(saves.size()), top + kPickerVisible);
            for (int i = top; i < end; i++) {
                text += (i == sel ? "> " : "  ");
                text += displayPath(saves[static_cast<size_t>(i)]);
                text += "\n";
            }
            text += "\nD-Pad: select  A: open  B/+: exit\n";
            drawScreen(text);
            dirty = false;
        }
        svcSleepThread(10000000ULL);  // 10 ms
    }
    return PickerResult::Exit;
}

// ------------------------------------------------------------- confirm/save

enum class ConfirmResult { Saved, BackToEdit };

// Shows the confirm screen. On A it applies the edits, writes the
// backup of the original bytes, then writes the edited file. Returns
// Saved after a successful write (the caller goes back to the picker).
ConfirmResult runConfirm(PadState& pad, fnv::SaveEditor& ed,
                         const std::string& path,
                         const std::vector<uint8_t>& originalBytes) {
    bool dirty = true;
    while (appletMainLoop()) {
        padUpdate(&pad);
        uint64_t down = padGetButtonsDown(&pad);
        if (down & HidNpadButton_B) return ConfirmResult::BackToEdit;
        if (down & HidNpadButton_A) {
            ed.applyEdits();

            // First free backup name: <path>.bak, then .bak1, .bak2, ...
            std::string backupPath = path + ".bak";
            for (int n = 1; pathExists(backupPath); n++)
                backupPath = path + ".bak" + std::to_string(n);

            if (!writeFile(backupPath, originalBytes.data(), originalBytes.size())) {
                showMessage("Backup failed, nothing was written.",
                            "Backup target: " + displayPath(backupPath));
                return ConfirmResult::BackToEdit;
            }
            const std::vector<uint8_t>& out = ed.bytes();
            if (!writeFile(path, out.data(), out.size())) {
                showMessage("Writing the save failed.",
                            "Target: " + displayPath(path));
                return ConfirmResult::BackToEdit;
            }
            showMessage("Saved. Backup: " + displayPath(backupPath), "");
            return ConfirmResult::Saved;
        }
        if (dirty) {
            std::string text;
            text += "FalloutNV VE - FNV-NX raw save editor\n";
            text += "Experimental. A backup is made before every save.\n\n";
            text += "Write changes to:\n";
            text += "  " + displayPath(path) + "\n\n";
            text += "A backup will be written next to the save first.\n\n";
            text += "A: save  B: back\n";
            drawScreen(text);
            dirty = false;
        }
        svcSleepThread(10000000ULL);  // 10 ms
    }
    return ConfirmResult::BackToEdit;
}

// ------------------------------------------------------------- add an item

enum class AddItemResult { Cancelled, Inserted };

// The add-item flow, mirroring the web editor: list only the items the
// core reports as eligible for this save (with the reason shown when
// none are), pick one, confirm, and land back on the edit menu with
// the new row present. Pending field edits are materialized with
// applyEdits() first, the same scratch-save step the web flow takes,
// because insertion re-derives everything from the byte image. The
// file itself is still written only through the normal save path, so
// the backup-first behaviour is unchanged.
AddItemResult runAddItem(PadState& pad, fnv::SaveEditor& ed) {
    const std::vector<fnv::InsertableItem> items = ed.insertableItems();
    if (items.empty()) {
        showMessage("No items can be added to this save.",
                    ed.insertableItemsNote());
        return AddItemResult::Cancelled;
    }

    int sel = 0;
    int top = 0;
    DirectionRepeat repeat;
    bool dirty = true;
    while (appletMainLoop()) {
        padUpdate(&pad);
        uint64_t down = padGetButtonsDown(&pad);
        uint64_t held = padGetButtons(&pad);
        uint64_t dirs = repeat.poll(down, held);

        if (down & HidNpadButton_B) return AddItemResult::Cancelled;
        if (down & HidNpadButton_A) {
            const fnv::InsertableItem pick = items[static_cast<size_t>(sel)];

            // Confirm screen.
            bool confirmed = false;
            bool decided = false;
            bool cd = true;
            while (appletMainLoop() && !decided) {
                padUpdate(&pad);
                uint64_t cdown = padGetButtonsDown(&pad);
                if (cdown & HidNpadButton_B) decided = true;
                if (cdown & HidNpadButton_A) {
                    confirmed = true;
                    decided = true;
                }
                if (cd) {
                    std::string text;
                    text += "FalloutNV VE - FNV-NX raw save editor\n";
                    text += "Experimental. A backup is made before every save.\n\n";
                    text += "Add this item to the inventory?\n";
                    text += "  " + pick.name + "  x1\n\n";
                    text += "Only simple consumables already registered in\n";
                    text += "this save can be added. The file is written when\n";
                    text += "you save from the edit menu, as usual.\n\n";
                    text += "A: add  B: back\n";
                    drawScreen(text);
                    cd = false;
                }
                svcSleepThread(10000000ULL);  // 10 ms
            }
            if (!confirmed) {
                dirty = true;
                continue;
            }

            ed.applyEdits();
            std::string err;
            if (!ed.insertItem(pick.fid, err)) {
                showMessage("Adding the item failed.", err);
                return AddItemResult::Cancelled;
            }
            showMessage("Added " + pick.name + ".",
                        "It is at the end of the inventory list.");
            return AddItemResult::Inserted;
        }
        if ((dirs & HidNpadButton_Up) && sel > 0) {
            sel--;
            dirty = true;
        }
        if ((dirs & HidNpadButton_Down) &&
            sel + 1 < static_cast<int>(items.size())) {
            sel++;
            dirty = true;
        }
        if (sel < top) top = sel;
        if (sel >= top + kPickerVisible) top = sel - kPickerVisible + 1;

        if (dirty) {
            std::string text;
            text += "FalloutNV VE - FNV-NX raw save editor\n";
            text += "Experimental. A backup is made before every save.\n\n";
            text += "Add an item (simple consumables only):\n";
            int end = std::min(static_cast<int>(items.size()),
                               top + kPickerVisible);
            for (int i = top; i < end; i++) {
                text += (i == sel ? "> " : "  ");
                text += items[static_cast<size_t>(i)].name;
                text += "\n";
            }
            text += "\nD-Pad: select  A: choose  B: back\n";
            drawScreen(text);
            dirty = false;
        }
        svcSleepThread(10000000ULL);  // 10 ms
    }
    return AddItemResult::Cancelled;
}

// ---------------------------------------------------------------- edit menu

enum class EditResult { BackToPicker, ExitApp };

EditResult runEdit(PadState& pad, fnv::SaveEditor& ed, const std::string& path,
                   const std::vector<uint8_t>& originalBytes) {
    std::vector<Row> rows = buildRows(ed);
    int sel = 0;
    while (sel < static_cast<int>(rows.size()) && rows[static_cast<size_t>(sel)].kind == RowKind::Header)
        sel++;
    int top = 0;
    bool invConditionMode = false;
    DirectionRepeat repeat;
    bool dirty = true;

    auto moveSelection = [&](int delta) {
        int next = sel;
        while (true) {
            next += delta;
            if (next < 0 || next >= static_cast<int>(rows.size())) return;
            if (rows[static_cast<size_t>(next)].kind != RowKind::Header) {
                sel = next;
                dirty = true;
                return;
            }
        }
    };

    while (appletMainLoop()) {
        padUpdate(&pad);
        uint64_t down = padGetButtonsDown(&pad);
        uint64_t held = padGetButtons(&pad);
        uint64_t dirs = repeat.poll(down, held);
        const Row& row = rows[static_cast<size_t>(sel)];

        if (down & HidNpadButton_B) return EditResult::BackToPicker;

        if (dirs & HidNpadButton_Up) moveSelection(-1);
        if (dirs & HidNpadButton_Down) moveSelection(1);

        int dir = 0;
        bool large = false;
        if (dirs & HidNpadButton_Left) dir = -1;
        if (dirs & HidNpadButton_Right) dir = 1;
        if (down & HidNpadButton_Y) {
            dir = -1;
            large = true;
        }
        if (down & HidNpadButton_X) {
            dir = 1;
            large = true;
        }
        if (dir != 0) {
            // Y/X are the large step of the left/right adjustment.
            bool largeStep = large || (down & (HidNpadButton_X | HidNpadButton_Y));
            adjustRow(row, ed, dir, largeStep, invConditionMode);
            dirty = true;
        }

        if ((down & (HidNpadButton_L | HidNpadButton_R)) &&
            row.kind == RowKind::Inventory) {
            const fnv::InvItem& item = ed.inventory()[static_cast<size_t>(row.index)];
            if (item.hasCondition) {
                invConditionMode = !invConditionMode;
                dirty = true;
            }
        }

        if (down & HidNpadButton_A) {
            if (row.kind == RowKind::Discard) return EditResult::BackToPicker;
            if (row.kind == RowKind::Save) {
                ConfirmResult res = runConfirm(pad, ed, path, originalBytes);
                if (res == ConfirmResult::Saved) return EditResult::BackToPicker;
                dirty = true;
            }
            if (row.kind == RowKind::AddItem) {
                if (runAddItem(pad, ed) == AddItemResult::Inserted) {
                    // The inventory grew: rebuild the rows so the new
                    // item shows at the end of the list.
                    rows = buildRows(ed);
                    if (sel >= static_cast<int>(rows.size()))
                        sel = static_cast<int>(rows.size()) - 1;
                    if (sel < 0) sel = 0;
                    if (rows[static_cast<size_t>(sel)].kind == RowKind::Header)
                        moveSelection(1);
                }
                dirty = true;
            }
        }

        if (sel < top) top = sel;
        if (sel >= top + kEditVisible) top = sel - kEditVisible + 1;

        if (dirty) {
            std::string text;
            text += "FalloutNV VE - FNV-NX raw save editor\n";
            text += "Experimental. A backup is made before every save.\n\n";
            text += "Name: " + ed.name + "\n";
            text += "Location: " + ed.location + "\n";
            text += "Karma: " + ed.karma + "\n";
            text += "Playtime: " + ed.playtime + "\n";
            text += "Level: " + std::to_string(ed.level) + "\n";
            if (ed.specialLocked())
                text += "SPECIAL values look non-standard in this save; SPECIAL editing is disabled.\n";
            if (!ed.inventoryOk())
                text += "Inventory could not be read: " + ed.inventoryError() + "\n";
            text += "\n";
            int end = std::min(static_cast<int>(rows.size()), top + kEditVisible);
            for (int i = top; i < end; i++) {
                const Row& r = rows[static_cast<size_t>(i)];
                text += (i == sel ? "> " : "  ");
                text += rowText(r, ed, invConditionMode);
                text += "\n";
            }
            text += "\nD-Pad: select/adjust  X/Y: bigger step  B: back\n";
            text += "Inventory rows: L/R switch between Qty and Condition editing.\n";
            drawScreen(text);
            dirty = false;
        }
        svcSleepThread(10000000ULL);  // 10 ms
    }
    return EditResult::ExitApp;
}

// Loads one save and runs the edit session for it. Writes nothing
// unless the user confirms inside the edit menu.
void runSaveSession(PadState& pad, const std::string& path) {
    std::vector<uint8_t> originalBytes;
    if (!readFile(path, originalBytes)) {
        showMessage("Could not read this save:", displayPath(path));
        return;
    }
    if (!fnv::hasRawMagic(originalBytes.data(), originalBytes.size())) {
        showMessage("Not a raw Fallout save (FO3SAVEGAME header missing).",
                    baseName(path));
        return;
    }
    fnv::SaveEditor ed;
    std::string err;
    if (!ed.load(originalBytes, err)) {
        showMessage("Could not parse this save:", err);
        return;
    }
    runEdit(pad, ed, path, originalBytes);
}

}  // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    consoleInit(NULL);

    PadState pad;
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    while (appletMainLoop()) {
        std::vector<std::string> saves = findSaves();
        if (saves.empty()) {
            std::string text;
            text += "FalloutNV VE - FNV-NX raw save editor\n";
            text += "Experimental. A backup is made before every save.\n\n";
            text += "No saves found under /switch/fnv-nx/renut/\n\n";
            text += "Press B or + to exit.\n";
            drawScreen(text);
            // Wait specifically for B or + here.
            bool done = false;
            while (appletMainLoop() && !done) {
                padUpdate(&pad);
                uint64_t down = padGetButtonsDown(&pad);
                if (down & (HidNpadButton_B | HidNpadButton_Plus)) done = true;
                consoleUpdate(NULL);
                svcSleepThread(10000000ULL);  // 10 ms
            }
            break;
        }
        int selected = 0;
        if (runPicker(pad, saves, selected) == PickerResult::Exit) break;
        runSaveSession(pad, saves[static_cast<size_t>(selected)]);
    }

    consoleExit(NULL);
    return 0;
}
