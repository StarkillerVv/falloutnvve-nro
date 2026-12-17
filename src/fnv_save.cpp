// fnv_save.cpp: portable parser core for Fallout: New Vegas raw saves.
//
// Implements docs/PORT-SPEC.md exactly (offset scan, read model,
// save_file write set, failure table F1..F13, Pip-Boy branch hardcoded
// to FormID 0x00015038) and the inventory parse of docs/INVENTORY.md
// (FormID table plus ItemsClass record walk). Standard C++20 only: no
// libnx, no OS calls, so the same file builds for the host tests and
// for the NRO.
#include "fnv_save.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "itemdb.inc"

namespace fnv {

const char* const kSpecialNames[7] = {
    "Strength",
    "Perception",
    "Endurance",
    "Charisma",
    "Intelligence",
    "Agility",
    "Luck",
};

const char* const kSkillNames[13] = {
    "Barter",
    "Energy Weapons",
    "Explosives",
    "Guns",
    "Lockpick",
    "Medicine",
    "Melee Weapons",
    "Repair",
    "Science",
    "Sneak",
    "Speech",
    "Survival",
    "Unarmed",
};

namespace {

// ---------------------------------------------------------------------------
// Low level helpers. All offsets are signed ints, mirroring the C#.
// ---------------------------------------------------------------------------

int32_t readLeI32(const uint8_t* p) {
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                 ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    int32_t out;
    std::memcpy(&out, &v, 4);
    return out;
}

float readLeF32(const uint8_t* p) {
    uint32_t bits = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                    ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    float out;
    std::memcpy(&out, &bits, 4);
    return out;
}

void writeLeI32(uint8_t* p, int32_t value) {
    uint32_t v;
    std::memcpy(&v, &value, 4);
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

void writeLeF32(uint8_t* p, float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    p[0] = (uint8_t)(bits & 0xFF);
    p[1] = (uint8_t)((bits >> 8) & 0xFF);
    p[2] = (uint8_t)((bits >> 16) & 0xFF);
    p[3] = (uint8_t)((bits >> 24) & 0xFF);
}

bool matchAt(const std::vector<uint8_t>& d, size_t pos, const uint8_t* pat,
             size_t n) {
    if (pos + n > d.size()) return false;
    return std::memcmp(d.data() + pos, pat, n) == 0;
}

// XLib ByteSearchFirst (spec 3.5): checks i while i < H - N, returns
// the first match, or 0 on miss.
int byteSearchFirst(const std::vector<uint8_t>& d, const uint8_t* pat, size_t n,
                    int start) {
    int h = (int)d.size();
    int nn = (int)n;
    for (int i = start; i < h - nn; i++) {
        if (std::memcmp(d.data() + i, pat, n) == 0) return i;
    }
    return 0;
}

// XLib ByteSearchLast: same scan and bound, returns the last match, or
// 0 on miss.
int byteSearchLast(const std::vector<uint8_t>& d, const uint8_t* pat, size_t n,
                   int start) {
    int h = (int)d.size();
    int nn = (int)n;
    int found = 0;
    for (int i = start; i < h - nn; i++) {
        if (std::memcmp(d.data() + i, pat, n) == 0) found = i;
    }
    return found;
}

// XLib ByteSearchAll: same scan and bound, all matches ascending.
std::vector<int> byteSearchAll(const std::vector<uint8_t>& d, const uint8_t* pat,
                               size_t n, int start) {
    std::vector<int> out;
    int h = (int)d.size();
    int nn = (int)n;
    for (int i = start; i < h - nn; i++) {
        if (std::memcmp(d.data() + i, pat, n) == 0) out.push_back(i);
    }
    return out;
}

// XLib ByteSearchFirstReverse (spec 3.5): caller guarantees start > 0
// and start + N <= H. Checks p while p > N, returns the highest match,
// or 0 on miss.
int byteSearchFirstReverse(const std::vector<uint8_t>& d, const uint8_t* pat,
                           size_t n, int start) {
    int nn = (int)n;
    for (int p = start; p > nn; p--) {
        if (std::memcmp(d.data() + p, pat, n) == 0) return p;
    }
    return 0;
}

// A search result of 0 is ambiguous (match at 0 or miss). These two
// predicates resolve it the way spec section 6 requires.
bool searchFound(const std::vector<uint8_t>& d, const uint8_t* pat, size_t n,
                 int result) {
    if (result != 0) return true;
    return matchAt(d, 0, pat, n);
}

// Writes bytes into buf at off when they fully fit; returns success.
bool putBytes(std::vector<uint8_t>& buf, int off, const uint8_t* src, size_t n) {
    if (off < 0 || (size_t)off + n > buf.size()) return false;
    std::memcpy(buf.data() + off, src, n);
    return true;
}

bool putF32(std::vector<uint8_t>& buf, int off, float value) {
    uint8_t tmp[4];
    writeLeF32(tmp, value);
    return putBytes(buf, off, tmp, 4);
}

const uint8_t kHdrPat[18] = {0x7C, 0x0D, 0x00, 0x7C, 'F', 'a', 'l', 'l',
                             'o',  'u',  't',  'N', 'V', '.', 'e', 's',
                             'm',  0x7C};
const uint8_t kStatPat[6] = {0x7C, 0xF4, 0x0F, 0x49, 0x40, 0x7C};

// ---------------------------------------------------------------------------
// Item database lookup, mirroring the web port's fnv-inventory.js
// (Database.cs): entries are scanned in stored order; the DLC groups
// have their FormID number remapped by the load order before matching,
// and a lookup hits the first entry whose number CONTAINS the FormID's
// 8-digit hex string.
// ---------------------------------------------------------------------------

// Group indices match itemdb.inc (Database.cs load order).
constexpr int kDbGroupCount = 9;
// The load-order plugin that drives each DLC group's prefix remap, or
// nullptr for groups that are never remapped.
const char* const kDlcPluginForGroup[kDbGroupCount] = {
    nullptr,              // falloutnv
    "LonesomeRoad.esm",   // lonesomeroad
    "OldWorldBlues.esm",  // oldworldblues
    "HonestHearts.esm",   // honesthearts
    "DeadMoney.esm",      // deadmoney
    nullptr,              // tribal
    nullptr,              // classic
    nullptr,              // caravan
    nullptr,              // mercenary
};

std::string fidHexStr(uint32_t fid) {
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%08X", (unsigned)fid);
    return std::string(buf, 8);
}

// JS String.replaceAll with a string pattern: all non-overlapping
// occurrences, scanned left to right, replacement text not rescanned.
std::string replaceAllStr(const std::string& s, const std::string& pat,
                          const std::string& rep) {
    if (pat.empty()) return s;
    std::string out;
    size_t pos = 0;
    while (true) {
        size_t hit = s.find(pat, pos);
        if (hit == std::string::npos) {
            out += s.substr(pos);
            break;
        }
        out += s.substr(pos, hit - pos);
        out += rep;
        pos = hit + pat.size();
    }
    return out;
}

// Per-group remap prefixes for one load order. The prefix for a DLC
// group is the string "0" + the index of its plugin in the load
// order; a later duplicate index wins (the C# loop keeps overwriting).
// An empty prefix means the group is used unmodified. A null load
// order applies no remap at all.
struct DbPrefixes {
    std::string prefix[kDbGroupCount];
};

DbPrefixes computeDbPrefixes(const std::vector<std::string>* loadOrder) {
    DbPrefixes p;
    if (!loadOrder) return p;
    for (size_t i = 0; i < loadOrder->size(); i++) {
        for (int g = 0; g < kDbGroupCount; g++) {
            if (kDlcPluginForGroup[g] && (*loadOrder)[i] == kDlcPluginForGroup[g])
                p.prefix[g] = "0" + std::to_string(i);
        }
    }
    return p;
}

// The stored number string of one database entry, with the DLC prefix
// remap for the given prefixes applied (the C# String.Replace("01",
// prefix): every non-overlapping "01" in the key is replaced).
std::string dbEntryNumber(size_t idx, const DbPrefixes& p) {
    std::string num = fidHexStr(kItemDbFids[idx]);
    const std::string& pre = p.prefix[kItemDbGroups[idx]];
    if (!pre.empty()) num = replaceAllStr(num, "01", pre);
    return num;
}

// First database entry whose (remapped) number contains the FormID's
// hex string, or -1. This is DatabaseClass.get_description / get_type.
int dbLookupIndex(uint32_t fid, const std::vector<std::string>* loadOrder) {
    DbPrefixes p = computeDbPrefixes(loadOrder);
    std::string hex = fidHexStr(fid);
    for (size_t i = 0; i < kItemDbCount; i++) {
        if (dbEntryNumber(i, p).find(hex) != std::string::npos) return (int)i;
    }
    return -1;
}

const char* dbEntryType(size_t idx) {
    return kItemDbTypes[kItemDbTypeIdx[idx]];
}

const char* dbEntryName(size_t idx) {
    return kItemDbNamePool + kItemDbNameOffs[idx];
}

}  // namespace

bool hasRawMagic(const uint8_t* data, size_t size) {
    static const char kMagic[11] = {'F', 'O', '3', 'S', 'A', 'V',
                                    'E', 'G', 'A', 'M', 'E'};
    if (data == nullptr || size < 11) return false;
    return std::memcmp(data, kMagic, 11) == 0;
}

const char* itemName(uint32_t fid) {
    int idx = dbLookupIndex(fid, nullptr);
    if (idx < 0) return nullptr;
    return dbEntryName((size_t)idx);
}

// ---------------------------------------------------------------------------
// load()
// ---------------------------------------------------------------------------

bool SaveEditor::load(const std::vector<uint8_t>& bytes, std::string& err) {
    const std::vector<uint8_t>& d = bytes;
    const int H = (int)d.size();

    // F1: raw magic.
    if (!hasRawMagic(d.data(), d.size())) {
        err = "not a raw Fallout NV save";
        return false;
    }

    // Step 1: plevel, index just past the 9th pipe byte (spec 2.1). F3.
    int plevel = 0;
    {
        int y = 0;
        while (y < 9) {
            if (plevel >= H) {
                err = "header malformed: fewer than 9 delimiters";
                return false;
            }
            if (d[plevel] == 0x7C) y++;
            plevel++;
        }
    }

    // Step 2: name offsets (spec 2.2). F4, F5.
    int pnameLast = 0;
    {
        if (H < 500) {
            err = "player name not found in first 500 bytes";
            return false;
        }
        int count = 0, start = 0, stop = 0;
        for (int x = 0; x < 500; x++) {
            if (d[x] == 0x7C) count++;
            if (count == 5) start = x;
            if (count == 6) stop = x;
        }
        int nameLen = stop - start - 1;
        if (count < 7 || nameLen <= 0) {
            err = "player name not found in first 500 bytes";
            return false;
        }
        const uint8_t* namePtr = d.data() + start + 2;
        std::vector<int> occ =
            byteSearchAll(d, namePtr, (size_t)nameLen, 0);
        if (occ.size() < 2) {
            err = "player name occurs fewer than 2 times";
            return false;
        }
        pnameLast = occ[1];
    }

    // Step 3: load order offset (spec 2.4). F7.
    int loadOffs = byteSearchFirst(d, kHdrPat, 18, 0);
    if (!searchFound(d, kHdrPat, 18, loadOffs)) {
        err = "FalloutNV.esm load-order anchor not found";
        return false;
    }

    // Step 4: stat anchor (spec 2.3). F6.
    int statstart = byteSearchFirst(d, kStatPat, 6, 0);
    if (!searchFound(d, kStatPat, 6, statstart)) {
        err = "stat block anchor not found";
        return false;
    }

    // Step 5: SPECIAL offsets (spec 2.5).
    int specialStr = pnameLast - 11;

    // Step 6: FormID table and player data offset (spec 2.6). F7, F8, F9.
    // The walked head position is also the File Location Table offset:
    // its first stored word is formidSize itself.
    int formidSize = 0;
    int32_t identifiers = 0;
    int formidEnd = 0;
    int tFltOffset = -1;
    {
        int head = loadOffs;
        if (head < 1) {
            err = "FalloutNV.esm load-order anchor not found";
            return false;
        }
        int addonCount = d[head - 1];
        int want = addonCount * 2 + 1;
        int x = 0;
        while (x < want) {
            if (head >= H) {
                err = "load-order section truncated";
                return false;
            }
            if (d[head] == 0x7C) x++;
            head++;
        }
        if (head < 0 || head + 4 > H) {
            err = "FormID table out of range";
            return false;
        }
        formidSize = readLeI32(d.data() + head);
        if (formidSize < 0 || (int64_t)formidSize + 4 > H) {
            err = "FormID table out of range";
            return false;
        }
        identifiers = readLeI32(d.data() + formidSize);
        int64_t end = (int64_t)formidSize + 4 + (int64_t)identifiers * 4;
        if (identifiers < 0 || end > H) {
            err = "FormID table out of range";
            return false;
        }
        formidEnd = (int)end;
        tFltOffset = head;
        // pdata_offset (head + 0xC) is computed for parity only; the
        // editor never consumes it, so it is not stored.
    }

    // Stat offsets from statstart (spec 2.8 and 2.9).
    int experiance = statstart - 0x02AC;
    int cweight = statstart - 0x02DF;
    int healthOff = statstart - 0x02D0;
    int actionOff = statstart - 0x02E4;
    int damageOff = statstart - 0x02C6;
    int critOff = statstart - 0x02D5;
    int karmaOff = statstart - 0x02AD;
    int radOff = statstart - 0x02BC;
    int speedOff = statstart - 0x02B7;
    int reloadOff = statstart - 0x02EE;
    int throwOff = statstart - 0x0307;
    int sizeOff = statstart - 0x002F;
    int h2oOff = statstart - 0x01B3;
    int sleepOff = statstart - 0x01A9;
    int damagetOff = statstart - 0x01A4;
    // Skill offsets in kSkillNames order.
    int skillOffs[13] = {
        statstart - 0x0298,  // Barter
        statstart - 0x03A8,  // Energy Weapons
        statstart - 0x0273,  // Explosives
        statstart - 0x0255,  // Guns
        statstart - 0x026E,  // Lockpick
        statstart - 0x0269,  // Medicine
        statstart - 0x0264,  // Melee Weapons
        statstart - 0x025F,  // Repair
        statstart - 0x025A,  // Science
        statstart - 0x0250,  // Sneak
        statstart - 0x024B,  // Speech
        statstart - 0x0246,  // Survival
        statstart - 0x0241,  // Unarmed
    };

    // F12: every field offset must fit its width inside the buffer.
    {
        auto fits4 = [&](int off) { return off >= 0 && off + 4 <= H; };
        const int statOffs[] = {experiance, cweight,    healthOff, actionOff,
                                damageOff,  critOff,    karmaOff,  radOff,
                                speedOff,   reloadOff,  throwOff,  sizeOff,
                                h2oOff,     sleepOff,   damagetOff};
        for (int off : statOffs) {
            if (!fits4(off)) {
                err = "stat offset out of range";
                return false;
            }
        }
        for (int off : skillOffs) {
            if (!fits4(off)) {
                err = "stat offset out of range";
                return false;
            }
        }
        if (specialStr < 0 || specialStr + 7 > H) {
            err = "stat offset out of range";
            return false;
        }
        if (plevel < 0 || plevel + 4 > H) {
            err = "stat offset out of range";
            return false;
        }
    }

    // Step 21: plevel2 (spec 2.10). Computed for parity, never written
    // and never stored; only its search preconditions are enforced.
    {
        uint8_t tmp[4] = {d[plevel], d[plevel + 1], d[plevel + 2], d[plevel + 3]};
        uint8_t swapped[4] = {tmp[3], tmp[2], tmp[1], tmp[0]};
        if (experiance > 0 && experiance + 4 <= H) {
            (void)byteSearchFirstReverse(d, swapped, 4, experiance);
        }
    }

    // Header slice and split (spec 1.2 step 1, 1.3). F2, F10.
    std::string tName, tLocation, tKarma, tPlaytime;
    int tLevel = 0;
    {
        int hsize = -1;
        for (int x = 0; x < H; x++) {
            if (d[x] == 0xFF) {
                hsize = x;
                break;
            }
        }
        if (hsize < 0) {
            err = "header terminator 0xFF not found";
            return false;
        }
        std::vector<std::string> parts;
        int segStart = 0;
        for (int x = 0; x <= hsize; x++) {
            if (x == hsize || d[x] == 0x7C) {
                parts.emplace_back((const char*)d.data() + segStart,
                                   (size_t)(x - segStart));
                segStart = x + 1;
            }
        }
        if (parts.size() < 14) {
            err = "header malformed: fewer than 14 fields";
            return false;
        }
        tName = parts[6];
        tKarma = parts[8];
        tLocation = parts[11];
        tPlaytime = parts[13];
        // Level: Conv.ToInt32(field 9 bytes, false), general form of
        // spec 3.3: first 4 bytes, zero padded on the right, LE.
        uint8_t buf[4] = {0, 0, 0, 0};
        size_t n = std::min(parts[9].size(), (size_t)4);
        if (n > 0) std::memcpy(buf, parts[9].data(), n);
        tLevel = readLeI32(buf);
    }

    // Load order scan (spec 1.4). A truncated walk is F8. The region is
    // an interleaved prefix|name|prefix|name list; every second token
    // (odd indices) is a plugin name, FalloutNV.esm first. The names
    // are stored: the insertion flow needs them for the DLC prefix
    // remap (Database.cs).
    std::vector<std::string> tLoadOrder;
    {
        if (loadOffs < 1) {
            err = "FalloutNV.esm load-order anchor not found";
            return false;
        }
        int maxCount = d[loadOffs - 1] * 2;
        int count = 0;
        int x = loadOffs + 1;
        while (count < maxCount) {
            if (x >= H) {
                err = "load-order section truncated";
                return false;
            }
            if (d[x] == 0x7C) count++;
            x++;
        }
        std::vector<std::string> parts;
        int segStart = loadOffs + 1;
        for (int i = loadOffs + 1; i <= x; i++) {
            if (i == x || d[i] == 0x7C) {
                parts.emplace_back((const char*)d.data() + segStart,
                                   (size_t)(i - segStart));
                segStart = i + 1;
            }
        }
        for (size_t i = 1; i < parts.size(); i += 2)
            tLoadOrder.push_back(parts[i]);
    }

    // Decode the stat fields (spec 7).
    int tSpecial[7];
    bool tSpecialLocked = false;
    for (int i = 0; i < 7; i++) {
        tSpecial[i] = d[specialStr + i];
        if (tSpecial[i] > 10) tSpecialLocked = true;
    }
    float tSkills[13];
    for (int i = 0; i < 13; i++) tSkills[i] = readLeF32(d.data() + skillOffs[i]);

    // -----------------------------------------------------------------------
    // Inventory (spec 2.7 plus INVENTORY.md). Soft failure: any problem
    // here leaves the stat load successful with inventoryOk_ false.
    // -----------------------------------------------------------------------
    std::vector<InvItem> tInventory;
    bool tInvOk = false;
    std::string tInvErr;
    std::vector<uint32_t> tFormidTable;
    int tInvFirst = -1;
    int tInvEnd = -1;
    {
        // FormID table, with the C# off-by-one replicated (INVENTORY
        // 2.2): entry x is read at formidSize + x * 4, so entry 0 is
        // the identifier count itself.
        std::vector<int32_t> fidArr;
        fidArr.reserve(identifiers > 0 ? (size_t)identifiers : 0);
        for (int32_t i = 0; i < identifiers; i++) {
            fidArr.push_back(readLeI32(d.data() + formidSize + (size_t)i * 4));
        }
        tFormidTable.assign(fidArr.begin(), fidArr.end());

        // fid_array(), Pip-Boy branch hardcoded (spec 5).
        int idx = 0;
        for (size_t i = 0; i < fidArr.size(); i++) {
            if (fidArr[i] == 0x00015038) {
                idx = (int)i;
                break;
            }
        }
        uint8_t noff[5] = {0x7C, (uint8_t)((idx >> 16) & 0xFF),
                           (uint8_t)((idx >> 8) & 0xFF), (uint8_t)(idx & 0xFF),
                           0x7C};
        int pinvEnd = byteSearchLast(d, noff, 5, 0);
        if (!searchFound(d, noff, 5, pinvEnd)) {
            tInvErr = "inventory section not found";
        } else if (pinvEnd <= 0 || pinvEnd + 5 > H) {
            tInvErr = "inventory section not found";
        } else {
            const uint8_t startPat[5] = {0x7C, 0x00, 0x00, 0x80, 0x3F};
            int pinvStart = byteSearchFirstReverse(d, startPat, 5, pinvEnd);
            if (pinvStart == 0) {
                tInvErr = "inventory section not found";
            } else {
                int pinvFitem = -1;
                for (int x = pinvStart; x + 9 < H; x++) {
                    if (d[x] == 0x7C && d[x + 4] == 0x7C && d[x + 9] == 0x7C) {
                        pinvFitem = x;
                        break;
                    }
                }
                if (pinvFitem < 0) {
                    tInvErr = "inventory section not found";
                } else {
                    const uint8_t endPat[5] = {0x7C, 0x00, 0x00, 0x00, 0x7C};
                    int e = byteSearchFirst(d, endPat, 5, pinvFitem);
                    int pinvEitem = e - 0x15;
                    if (!searchFound(d, endPat, 5, e) || pinvEitem <= pinvFitem) {
                        tInvErr = "inventory section not found";
                    } else {
                        // ItemsClass record walk over the slice
                        // (INVENTORY 2.3, Items.cs tokenize_items
                        // replicated including its skip-ahead).
                        const uint8_t* slice = d.data() + pinvFitem;
                        int sliceLen = pinvEitem - pinvFitem;
                        std::vector<int> tokens;
                        for (int x = 0; x < sliceLen;) {
                            if (sliceLen > x + 4) {
                                if (slice[x] == 0x7C && slice[x + 1] != 0x7C &&
                                    slice[x + 2] != 0x7C &&
                                    slice[x + 3] != 0x7C &&
                                    slice[x + 4] == 0x7C) {
                                    tokens.push_back(x);
                                    x += 4;
                                }
                            } else {
                                tokens.push_back(sliceLen);
                                x += 4;
                            }
                            x += 1;
                        }
                        for (size_t t = 0; t + 1 < tokens.size(); t++) {
                            int recRel = tokens[t];
                            int recLen = tokens[t + 1] - tokens[t];
                            if (recLen <= 9) continue;
                            const uint8_t* rec = slice + recRel;
                            int32_t sid = ((int32_t)rec[1] << 16) |
                                          ((int32_t)rec[2] << 8) |
                                          (int32_t)rec[3];
                            if (sid == 0 || sid >= (int32_t)fidArr.size())
                                continue;
                            InvItem item{};
                            item.fid = (uint32_t)fidArr[sid];
                            item.sid = sid;
                            item.recordLength = (size_t)recLen;
                            bool hasQty = true;
                            for (int q = 5; q < 9; q++) {
                                if (rec[q] == 0x7C) hasQty = false;
                            }
                            item.qty = hasQty ? readLeI32(rec + 5) : -1;
                            item.hasCondition = false;
                            item.condition = 0.0f;
                            item.recordOffset = (size_t)(pinvFitem + recRel);
                            item.conditionOffset = 0;
                            if (recLen > 15) {
                                for (int cx = 10; cx < recLen - 1; cx++) {
                                    if (rec[cx] == 0x7C && rec[cx + 1] == 0x25 &&
                                        recLen >= cx + 5 && cx + 7 <= recLen) {
                                        item.hasCondition = true;
                                        item.condition =
                                            readLeF32(rec + cx + 3);
                                        item.conditionOffset =
                                            item.recordOffset + (size_t)cx + 3;
                                        break;
                                    }
                                }
                            }
                            tInventory.push_back(item);
                        }
                        tInvOk = true;
                        tInvFirst = pinvFitem;
                        tInvEnd = pinvEitem;
                    }
                }
            }
        }
        (void)formidEnd;
    }

    // Commit: only now does the object change (spec 1.1).
    bytes_ = bytes;
    name = tName;
    location = tLocation;
    karma = tKarma;
    playtime = tPlaytime;
    level = tLevel;
    for (int i = 0; i < 7; i++) special[i] = tSpecial[i];
    for (int i = 0; i < 13; i++) skills[i] = tSkills[i];
    xp = readLeF32(d.data() + experiance);
    carryWeight = readLeF32(d.data() + cweight);
    health = readLeF32(d.data() + healthOff);
    actionPoints = readLeF32(d.data() + actionOff);
    damageResist = readLeF32(d.data() + damageOff);
    radResist = readLeF32(d.data() + radOff);
    karmaValue = readLeF32(d.data() + karmaOff);
    crit = readLeF32(d.data() + critOff);
    speed = readLeF32(d.data() + speedOff);
    reload = readLeF32(d.data() + reloadOff);
    throwDist = readLeF32(d.data() + throwOff);
    playerSize = readLeF32(d.data() + sizeOff);
    h2o = readLeF32(d.data() + h2oOff);
    sleep = readLeF32(d.data() + sleepOff);
    damageTol = readLeF32(d.data() + damagetOff);

    offSpecial = specialStr;
    for (int i = 0; i < 13; i++) offSkills[i] = skillOffs[i];
    offXp = experiance;
    offCarryWeight = cweight;
    offHealth = healthOff;
    offActionPoints = actionOff;
    offDamageResist = damageOff;
    offRadResist = radOff;
    offKarmaValue = karmaOff;
    offCrit = critOff;
    offSpeed = speedOff;
    offReload = reloadOff;
    offThrowDist = throwOff;
    offPlayerSize = sizeOff;
    offH2o = h2oOff;
    offSleep = sleepOff;
    offDamageTol = damagetOff;
    specialLocked_ = tSpecialLocked;
    inventory_ = tInventory;
    inventoryOk_ = tInvOk;
    inventoryError_ = tInvErr;
    loadOrder_ = tLoadOrder;
    formidTable_ = tFormidTable;
    fltOffset_ = tFltOffset;
    invFirstItem_ = tInvFirst;
    invEndItem_ = tInvEnd;
    loaded_ = true;
    err.clear();
    return true;
}

const std::vector<uint8_t>& SaveEditor::bytes() const { return bytes_; }

const std::vector<InvItem>& SaveEditor::inventory() const { return inventory_; }

bool SaveEditor::inventoryOk() const { return inventoryOk_; }

std::string SaveEditor::inventoryError() const { return inventoryError_; }

bool SaveEditor::specialLocked() const { return specialLocked_; }

const std::vector<std::string>& SaveEditor::loadOrder() const {
    return loadOrder_;
}

const std::vector<uint32_t>& SaveEditor::formidTable() const {
    return formidTable_;
}

size_t SaveEditor::fltOffset() const {
    return fltOffset_ < 0 ? 0 : (size_t)fltOffset_;
}

size_t SaveEditor::inventoryFirstItem() const {
    return invFirstItem_ < 0 ? 0 : (size_t)invFirstItem_;
}

size_t SaveEditor::inventoryEndItem() const {
    return invEndItem_ < 0 ? 0 : (size_t)invEndItem_;
}

// ---------------------------------------------------------------------------
// applyEdits(): the save_file write set of spec section 4, in order.
// Level is never written. Nothing outside the write set is touched.
// ---------------------------------------------------------------------------

void SaveEditor::applyEdits() {
    if (!loaded_) return;

    // Block 1: SPECIAL, one 7-byte write at special_str, low byte of
    // the int16 LE encoding per attribute. Skipped when SPECIAL is
    // locked (spec section 6).
    if (!specialLocked_) {
        uint8_t arr[7];
        for (int i = 0; i < 7; i++) {
            int16_t v = (int16_t)special[i];
            uint16_t u;
            std::memcpy(&u, &v, 2);
            arr[i] = (uint8_t)(u & 0xFF);
        }
        putBytes(bytes_, offSpecial, arr, 7);
    }

    // Block 2: skills, in the order of spec 4.2, which is also the
    // kSkillNames order used for skills[] and offSkills[].
    for (int i = 0; i < 13; i++) putF32(bytes_, offSkills[i], skills[i]);

    // Block 3: extra stats, in the order of spec 4.3. Karma runs
    // before the XP write of block 4, which overwrites karma bytes
    // 1 to 3 through the overlap of spec 2.8.
    putF32(bytes_, offCarryWeight, carryWeight);
    putF32(bytes_, offHealth, health);
    putF32(bytes_, offActionPoints, actionPoints);
    putF32(bytes_, offDamageResist, damageResist);
    putF32(bytes_, offRadResist, radResist);
    putF32(bytes_, offKarmaValue, karmaValue);
    putF32(bytes_, offCrit, crit);
    putF32(bytes_, offSpeed, speed);
    putF32(bytes_, offReload, reload);
    putF32(bytes_, offThrowDist, throwDist);
    putF32(bytes_, offPlayerSize, playerSize);
    putF32(bytes_, offH2o, h2o);
    putF32(bytes_, offSleep, sleep);
    putF32(bytes_, offDamageTol, damageTol);

    // Block 4: XP, absolute float32 at the experiance offset (spec
    // 4.4). The desktop negative-input adjustment is a UI gesture and
    // is not applied here.
    putF32(bytes_, offXp, xp);
}

// ---------------------------------------------------------------------------
// Inventory writes (INVENTORY.md section 3). Both write immediately
// into the internal buffer; neither goes through applyEdits().
// ---------------------------------------------------------------------------

void SaveEditor::setItemQty(size_t index, int32_t qty) {
    if (index >= inventory_.size()) return;
    InvItem& item = inventory_[index];
    if (item.qty == -1) return;  // sentinel: no quantity field to write
    size_t off = item.recordOffset + 5;
    if (off + 4 > bytes_.size()) return;
    writeLeI32(bytes_.data() + off, qty);
    item.qty = qty;
}

void SaveEditor::setItemCondition(size_t index, float value) {
    if (index >= inventory_.size()) return;
    InvItem& item = inventory_[index];
    if (!item.hasCondition) return;
    size_t off = item.conditionOffset;
    if (off < 3 || off + 4 > bytes_.size()) return;
    // Gate on the write-side marker pattern (INVENTORY.md section 6):
    // the bytes just before the float must be 7C 25 7C.
    if (bytes_[off - 3] != 0x7C || bytes_[off - 2] != 0x25 ||
        bytes_[off - 1] != 0x7C)
        return;
    writeLeF32(bytes_.data() + off, value);
    item.condition = value;
}

// ---------------------------------------------------------------------------
// True item insertion. Mirrors the web editor's insertItem and
// FNVCore.inspectStructure: inserting a record grows the file, so the
// stored values that point past the inventory move with it. The
// adjustment set is the File Location Table offsets for formIDArray,
// history and globalData2, plus the stored data length of the change
// form that contains the inventory (the player form), each grown by
// the record length. No FormID table entry is ever added.
// ---------------------------------------------------------------------------

namespace {

// The template is an existing simple consumable record the new record
// can be cloned from: resolved type ALCH, exactly 11 bytes, with a
// real quantity field and no condition. The LAST such record at or
// before the insertion point wins.
const InvItem* findTemplate(const SaveEditor& ed) {
    const InvItem* best = nullptr;
    const size_t insertionPoint = ed.inventoryEndItem();
    for (const InvItem& item : ed.inventory()) {
        int idx = dbLookupIndex(item.fid, &ed.loadOrder());
        if (idx < 0 || std::strcmp(dbEntryType((size_t)idx), "ALCH") != 0)
            continue;
        if (item.recordLength != 11) continue;
        if (item.qty == -1) continue;
        if (item.hasCondition) continue;
        if (item.recordOffset + item.recordLength > insertionPoint) continue;
        best = &item;
    }
    return best;
}

struct ChangeFormInfo {
    size_t index = 0;
    size_t offset = 0;
    int lengthSelector = 0;
    size_t lengthFieldOffset = 0;
    int lengthFieldSize = 0;
    uint32_t dataLength = 0;
    size_t dataStart = 0;
    size_t dataEnd = 0;
};

struct StructureInfo {
    uint32_t flt[8] = {};
    std::vector<ChangeFormInfo> forms;
    size_t walkEnd = 0;
    size_t playerFormIndex = 0;
};

uint32_t readLeU32(const uint8_t* p) { return (uint32_t)readLeI32(p); }

uint32_t readLengthField(const uint8_t* p, int size) {
    if (size == 1) return p[0];
    if (size == 2) return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
    return readLeU32(p);
}

void writeLengthField(uint8_t* p, int size, uint32_t value) {
    if (size == 1) {
        p[0] = (uint8_t)(value & 0xFF);
        return;
    }
    if (size == 2) {
        p[0] = (uint8_t)(value & 0xFF);
        p[1] = (uint8_t)((value >> 8) & 0xFF);
        return;
    }
    writeLeI32(p, (int32_t)value);
}

// The game-side structure walk of FNVCore.inspectStructure: read the
// File Location Table at fltOffset, walk every change form from the
// stored changeForms offset, require the walk to land byte-exact on
// the stored globalData2 offset, and find the unique change form
// whose data contains the inventory slice [firstItem, endItem).
bool inspectStructure(const std::vector<uint8_t>& data, size_t fltOffset,
                      size_t firstItem, size_t endItem, StructureInfo& out,
                      std::string& err) {
    const size_t len = data.size();
    if (fltOffset + 32 > len) {
        err = "truncated file, File Location Table runs past end of file";
        return false;
    }
    for (int i = 0; i < 8; i++)
        out.flt[i] = readLeU32(data.data() + fltOffset + (size_t)i * 4);
    const uint32_t changeForms = out.flt[3];
    const uint32_t globalData2 = out.flt[4];
    const uint32_t changeFormCount = out.flt[7];

    out.forms.clear();
    size_t pos = changeForms;
    for (uint32_t i = 0; i < changeFormCount; i++) {
        const size_t offset = pos;
        // Header minimum: RefID 3, flags 4, type 1, version 1, length 1.
        if (offset + 10 > len) {
            err = "truncated file, change form header runs past end of file";
            return false;
        }
        const uint8_t typeByte = data[offset + 7];
        const int lengthSelector = typeByte >> 6;
        if (lengthSelector == 3) {
            err = "invalid length selector 3 in a change form";
            return false;
        }
        const int lengthFieldSize = (lengthSelector == 0)  ? 1
                                    : (lengthSelector == 1) ? 2
                                                            : 4;
        ChangeFormInfo form;
        form.index = i;
        form.offset = offset;
        form.lengthSelector = lengthSelector;
        form.lengthFieldOffset = offset + 9;
        form.lengthFieldSize = lengthFieldSize;
        if (form.lengthFieldOffset + (size_t)lengthFieldSize > len) {
            err = "truncated file, change form length field runs past end "
                  "of file";
            return false;
        }
        form.dataLength =
            readLengthField(data.data() + form.lengthFieldOffset, lengthFieldSize);
        form.dataStart = form.lengthFieldOffset + (size_t)lengthFieldSize;
        form.dataEnd = form.dataStart + form.dataLength;
        if (form.dataEnd > len) {
            err = "truncated file, change form data runs past end of file";
            return false;
        }
        out.forms.push_back(form);
        pos = form.dataEnd;
    }
    out.walkEnd = pos;
    if (out.walkEnd != globalData2) {
        err = "change form walk does not end at the Global Data Table 2 "
              "offset";
        return false;
    }

    size_t containing = 0;
    size_t containingIndex = 0;
    for (const ChangeFormInfo& form : out.forms) {
        if (form.dataStart <= firstItem && endItem <= form.dataEnd) {
            containing++;
            containingIndex = form.index;
        }
    }
    if (containing == 0) {
        err = "no change form contains the inventory slice";
        return false;
    }
    if (containing > 1) {
        err = "ambiguous change form for the inventory slice";
        return false;
    }
    out.playerFormIndex = containingIndex;
    return true;
}

bool isHex8(const std::string& s) {
    if (s.size() != 8) return false;
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                        (c >= 'A' && c <= 'F');
        if (!ok) return false;
    }
    return true;
}

bool f32BitsEq(float a, float b) {
    uint32_t x, y;
    std::memcpy(&x, &a, 4);
    std::memcpy(&y, &b, 4);
    return x == y;
}

}  // namespace

std::vector<InsertableItem> SaveEditor::insertableItems() const {
    std::vector<InsertableItem> out;
    if (!loaded_ || !inventoryOk_) return out;
    if (!findTemplate(*this)) return out;

    DbPrefixes prefixes = computeDbPrefixes(&loadOrder_);
    std::vector<uint32_t> seen;
    for (size_t i = 0; i < kItemDbCount; i++) {
        if (std::strcmp(dbEntryType(i), "ALCH") != 0) continue;
        std::string num = dbEntryNumber(i, prefixes);
        if (!isHex8(num)) continue;
        uint32_t fid = (uint32_t)std::stoul(num, nullptr, 16);
        bool dup = false;
        for (uint32_t s : seen)
            if (s == fid) dup = true;
        if (dup) continue;
        int sid = -1;
        for (size_t s = 1; s < formidTable_.size(); s++) {
            if (formidTable_[s] == fid) {
                sid = (int)s;
                break;
            }
        }
        if (sid <= 0) continue;
        const uint8_t b0 = (uint8_t)((sid >> 16) & 0xFF);
        const uint8_t b1 = (uint8_t)((sid >> 8) & 0xFF);
        const uint8_t b2 = (uint8_t)(sid & 0xFF);
        if (b0 == 0x7C || b1 == 0x7C || b2 == 0x7C) continue;
        bool exists = false;
        for (const InvItem& item : inventory_)
            if (item.fid == fid) exists = true;
        if (exists) continue;
        const char* name = dbEntryName(i);
        if (!name[0] || std::strcmp(name, "UNKNOWN") == 0) continue;
        seen.push_back(fid);
        InsertableItem entry;
        entry.fid = fid;
        entry.sid = sid;
        entry.name = name;
        out.push_back(entry);
    }
    std::sort(out.begin(), out.end(),
              [](const InsertableItem& a, const InsertableItem& b) {
                  std::string an = a.name, bn = b.name;
                  for (char& c : an) c = (char)std::tolower((unsigned char)c);
                  for (char& c : bn) c = (char)std::tolower((unsigned char)c);
                  if (an != bn) return an < bn;
                  return a.fid < b.fid;
              });
    return out;
}

std::string SaveEditor::insertableItemsNote() const {
    if (!loaded_) return "No save is loaded.";
    if (!inventoryOk_)
        return "Inventory could not be read: " + inventoryError_;
    if (!findTemplate(*this))
        return "No usable template record: adding an item needs an "
               "existing simple consumable record (11 bytes, with a "
               "quantity and no condition) in the inventory to clone.";
    if (insertableItems().empty())
        return "No eligible items: only simple consumables (ALCH) "
               "already registered in this save and not already in the "
               "inventory can be added.";
    return "";
}

bool SaveEditor::insertItem(uint32_t fid, std::string& err) {
    if (!loaded_) {
        err = "no save is loaded";
        return false;
    }

    // Re-parse from the current bytes so eligibility and every offset
    // are recomputed from scratch (the web insertItem does the same).
    SaveEditor before;
    if (!before.load(bytes_, err)) {
        err = "insertion aborted, the current save no longer parses: " + err;
        return false;
    }
    if (!before.inventoryOk()) {
        err = "insertion aborted: " + before.inventoryError();
        return false;
    }
    const std::vector<uint8_t>& beforeBytes = before.bytes();

    std::vector<InsertableItem> eligible = before.insertableItems();
    const InsertableItem* chosen = nullptr;
    for (const InsertableItem& e : eligible)
        if (e.fid == fid) chosen = &e;
    if (!chosen) {
        err = "item is not eligible for insertion (it must be a simple "
              "consumable already registered in this save, not already "
              "in the inventory, with no 0x7C byte in its SID and a "
              "usable template record)";
        return false;
    }
    const int32_t sid = chosen->sid;

    const size_t insertionPoint = before.inventoryEndItem();
    const InvItem* templateItem = findTemplate(before);
    if (!templateItem) {
        err = "no usable template record (a simple 11 byte ALCH record "
              "is required)";
        return false;
    }
    const int N = (int)templateItem->recordLength;
    if (N != 11) {
        err = "template record length is not 11";
        return false;
    }

    // Clone the template record, then replace the SID and the quantity.
    // Byte 10 (the extra byte) and the frame bytes come from the
    // template.
    std::vector<uint8_t> record(
        beforeBytes.begin() + (ptrdiff_t)templateItem->recordOffset,
        beforeBytes.begin() + (ptrdiff_t)(templateItem->recordOffset + (size_t)N));
    record[1] = (uint8_t)((sid >> 16) & 0xFF);
    record[2] = (uint8_t)((sid >> 8) & 0xFF);
    record[3] = (uint8_t)(sid & 0xFF);
    writeLeI32(record.data() + 5, 1);

    if (record[0] != 0x7C || record[4] != 0x7C || record[9] != 0x7C) {
        err = "new record framing is invalid (bytes 0, 4 and 9 must be "
              "0x7C)";
        return false;
    }
    for (int b = 1; b <= 3; b++) {
        if (record[b] == 0x7C) {
            err = "SID contains a 0x7C byte";
            return false;
        }
    }
    for (int b = 5; b <= 8; b++) {
        if (record[b] == 0x7C) {
            err = "quantity contains a 0x7C byte";
            return false;
        }
    }

    StructureInfo st;
    if (!inspectStructure(beforeBytes, before.fltOffset(),
                          before.inventoryFirstItem(),
                          before.inventoryEndItem(), st, err)) {
        err = "insertion aborted: " + err;
        return false;
    }
    if (!(st.flt[0] > insertionPoint) || !(st.flt[1] > insertionPoint) ||
        !(st.flt[4] > insertionPoint)) {
        err = "a File Location Table offset that must move is not after "
              "the insertion point";
        return false;
    }
    const ChangeFormInfo& pf = st.forms[st.playerFormIndex];
    const uint32_t newLen = pf.dataLength + (uint32_t)N;
    const uint32_t lenLimit = pf.lengthSelector == 0   ? 255u
                              : pf.lengthSelector == 1 ? 65535u
                                                       : 0xFFFFFFFFu;
    if (newLen > lenLimit) {
        err = "player form length does not fit its existing length field "
              "width";
        return false;
    }

    // Splice the record in at the insertion point.
    std::vector<uint8_t> mutated;
    mutated.reserve(beforeBytes.size() + (size_t)N);
    mutated.insert(mutated.end(), beforeBytes.begin(),
                   beforeBytes.begin() + (ptrdiff_t)insertionPoint);
    mutated.insert(mutated.end(), record.begin(), record.end());
    mutated.insert(mutated.end(),
                   beforeBytes.begin() + (ptrdiff_t)insertionPoint,
                   beforeBytes.end());

    // Ledger: the three FLT offsets past the insertion point, and the
    // player form stored length, all at their original file offsets.
    const size_t fltOffset = before.fltOffset();
    writeLeI32(mutated.data() + fltOffset + 0, (int32_t)(st.flt[0] + (uint32_t)N));
    writeLeI32(mutated.data() + fltOffset + 4, (int32_t)(st.flt[1] + (uint32_t)N));
    writeLeI32(mutated.data() + fltOffset + 16, (int32_t)(st.flt[4] + (uint32_t)N));
    writeLengthField(mutated.data() + pf.lengthFieldOffset, pf.lengthFieldSize,
                     newLen);

    // Verification gate. Every check must pass or nothing is committed.

    // (a) Length grew by exactly the record length.
    if (mutated.size() != beforeBytes.size() + (size_t)N) {
        err = "verification failed, mutated length is not the original "
              "length plus the record length";
        return false;
    }

    // (b) Byte-diff discipline: the suffix is the original suffix
    // shifted by N, and the prefix is unchanged except in the allowed
    // ledger ranges.
    if (!std::equal(mutated.begin() + (ptrdiff_t)(insertionPoint + (size_t)N),
                    mutated.end(),
                    beforeBytes.begin() + (ptrdiff_t)insertionPoint)) {
        err = "verification failed, bytes after the insertion point changed";
        return false;
    }
    {
        const size_t allowed[4][2] = {
            {fltOffset + 0, fltOffset + 4},
            {fltOffset + 4, fltOffset + 8},
            {fltOffset + 16, fltOffset + 20},
            {pf.lengthFieldOffset, pf.lengthFieldOffset + (size_t)pf.lengthFieldSize},
        };
        for (size_t p = 0; p < insertionPoint; p++) {
            if (mutated[p] == beforeBytes[p]) continue;
            bool inAllowed = false;
            for (const auto& range : allowed)
                if (p >= range[0] && p < range[1]) inAllowed = true;
            if (!inAllowed) {
                err = "verification failed, unexpected byte change before "
                      "the insertion point";
                return false;
            }
        }
    }

    // (c) Ledger read-back from the mutated bytes: three FLT words
    // moved by N, five unchanged, player form length updated.
    for (int i = 0; i < 8; i++) {
        const uint32_t after =
            readLeU32(mutated.data() + fltOffset + (size_t)i * 4);
        const bool moved = (i == 0 || i == 1 || i == 4);
        const uint32_t expected = moved ? st.flt[i] + (uint32_t)N : st.flt[i];
        if (after != expected) {
            err = "verification failed, File Location Table value was not "
                  "updated as expected";
            return false;
        }
    }
    if (readLengthField(mutated.data() + pf.lengthFieldOffset,
                        pf.lengthFieldSize) != newLen) {
        err = "verification failed, player form length was not updated";
        return false;
    }

    // (d) Full structural walk on a fresh parse of the mutated bytes.
    SaveEditor after;
    if (!after.load(mutated, err)) {
        err = "verification failed, the mutated save no longer parses: " + err;
        return false;
    }
    StructureInfo stAfter;
    if (!inspectStructure(mutated, after.fltOffset(), after.inventoryFirstItem(),
                          after.inventoryEndItem(), stAfter, err)) {
        err = "verification failed, mutated structure walk: " + err;
        return false;
    }
    {
        const ChangeFormInfo& pfAfter = stAfter.forms[stAfter.playerFormIndex];
        const ChangeFormInfo& pfBefore = st.forms[st.playerFormIndex];
        if (stAfter.playerFormIndex != st.playerFormIndex ||
            pfAfter.dataLength != newLen ||
            pfAfter.lengthSelector != pfBefore.lengthSelector ||
            pfAfter.lengthFieldOffset != pfBefore.lengthFieldOffset) {
            err = "verification failed, player form length, selector or "
                  "field offset changed shape";
            return false;
        }
    }

    // (e) Header, load order, character values and the FormID table
    // are all unchanged.
    if (after.name != before.name || after.location != before.location ||
        after.karma != before.karma || after.playtime != before.playtime ||
        after.level != before.level ||
        after.loadOrder() != before.loadOrder() ||
        after.formidTable() != before.formidTable()) {
        err = "verification failed, header, load order or FormID table "
              "changed";
        return false;
    }
    {
        bool same = true;
        for (int i = 0; i < 7; i++)
            if (after.special[i] != before.special[i]) same = false;
        for (int i = 0; i < 13; i++)
            if (!f32BitsEq(after.skills[i], before.skills[i])) same = false;
        const float afterStats[15] = {
            after.xp,        after.carryWeight, after.health,
            after.actionPoints, after.damageResist, after.radResist,
            after.karmaValue, after.crit,       after.speed,
            after.reload,    after.throwDist,   after.playerSize,
            after.h2o,       after.sleep,       after.damageTol};
        const float beforeStats[15] = {
            before.xp,        before.carryWeight, before.health,
            before.actionPoints, before.damageResist, before.radResist,
            before.karmaValue, before.crit,       before.speed,
            before.reload,    before.throwDist,   before.playerSize,
            before.h2o,       before.sleep,       before.damageTol};
        for (int i = 0; i < 15; i++)
            if (!f32BitsEq(afterStats[i], beforeStats[i])) same = false;
        if (!same) {
            err = "verification failed, character values changed";
            return false;
        }
    }

    // (f) Inventory re-parse: every pre-existing record identical, and
    // the last record is the new item.
    if (!after.inventoryOk()) {
        err = "verification failed, mutated inventory did not parse";
        return false;
    }
    if (after.inventory().size() != before.inventory().size() + 1) {
        err = "verification failed, inventory count did not grow by one";
        return false;
    }
    for (size_t i = 0; i < before.inventory().size(); i++) {
        const InvItem& bItem = before.inventory()[i];
        const InvItem& aItem = after.inventory()[i];
        if (aItem.fid != bItem.fid || aItem.sid != bItem.sid ||
            aItem.qty != bItem.qty ||
            aItem.hasCondition != bItem.hasCondition ||
            (aItem.hasCondition && !f32BitsEq(aItem.condition, bItem.condition))) {
            err = "verification failed, a pre-existing inventory record "
                  "changed";
            return false;
        }
        const size_t expectedOffset =
            bItem.recordOffset >= insertionPoint
                ? bItem.recordOffset + (size_t)N
                : bItem.recordOffset;
        if (aItem.recordOffset != expectedOffset) {
            err = "verification failed, a pre-existing inventory record "
                  "moved unexpectedly";
            return false;
        }
        if (!std::equal(mutated.begin() + (ptrdiff_t)aItem.recordOffset,
                        mutated.begin() + (ptrdiff_t)(aItem.recordOffset +
                                                      bItem.recordLength),
                        beforeBytes.begin() + (ptrdiff_t)bItem.recordOffset)) {
            err = "verification failed, a pre-existing inventory record's "
                  "bytes changed";
            return false;
        }
    }
    {
        const InvItem& last = after.inventory().back();
        if (last.fid != fid || last.sid != sid || last.qty != 1 ||
            last.hasCondition) {
            err = "verification failed, the last inventory record is not "
                  "the new item";
            return false;
        }
        if (!std::equal(mutated.begin() + (ptrdiff_t)last.recordOffset,
                        mutated.begin() + (ptrdiff_t)(last.recordOffset +
                                                      record.size()),
                        record.begin())) {
            err = "verification failed, the new record bytes do not match "
                  "the built record";
            return false;
        }
    }

    // Commit: adopt the re-parsed mutated save wholesale. Its decoded
    // fields were just proven equal to the pre-insertion values.
    *this = after;
    err.clear();
    return true;
}

}  // namespace fnv
