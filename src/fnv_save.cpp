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

}  // namespace

bool hasRawMagic(const uint8_t* data, size_t size) {
    static const char kMagic[11] = {'F', 'O', '3', 'S', 'A', 'V',
                                    'E', 'G', 'A', 'M', 'E'};
    if (data == nullptr || size < 11) return false;
    return std::memcmp(data, kMagic, 11) == 0;
}

const char* itemName(uint32_t fid) {
    size_t lo = 0, hi = kItemDbCount;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (kItemDbFids[mid] < fid)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < kItemDbCount && kItemDbFids[lo] == fid)
        return kItemDbNamePool + kItemDbNameOffs[lo];
    return nullptr;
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
    int formidSize = 0;
    int32_t identifiers = 0;
    int formidEnd = 0;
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

    // Load order scan (spec 1.4), for validation only: the editor does
    // not store the load sequence. A truncated walk is F8.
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
    {
        // FormID table, with the C# off-by-one replicated (INVENTORY
        // 2.2): entry x is read at formidSize + x * 4, so entry 0 is
        // the identifier count itself.
        std::vector<int32_t> fidArr;
        fidArr.reserve(identifiers > 0 ? (size_t)identifiers : 0);
        for (int32_t i = 0; i < identifiers; i++) {
            fidArr.push_back(readLeI32(d.data() + formidSize + (size_t)i * 4));
        }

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
    loaded_ = true;
    err.clear();
    return true;
}

const std::vector<uint8_t>& SaveEditor::bytes() const { return bytes_; }

const std::vector<InvItem>& SaveEditor::inventory() const { return inventory_; }

bool SaveEditor::inventoryOk() const { return inventoryOk_; }

std::string SaveEditor::inventoryError() const { return inventoryError_; }

bool SaveEditor::specialLocked() const { return specialLocked_; }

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

}  // namespace fnv
