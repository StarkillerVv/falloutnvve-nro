// fnv_save.h: portable parser core for Fallout: New Vegas raw save files.
//
// This header is standard C++ only. It must not include any libnx or
// Switch headers, so the same code builds and runs in the host tests
// under tests/host/ and inside the NRO.
//
// A raw save is the FO3SAVEGAME image that FNV-NX loads directly (the
// savegame.dat payload), as opposed to an Xbox 360 container file.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fnv {

// Canonical S.P.E.C.I.A.L. attribute names, in file order.
extern const char* const kSpecialNames[7];

// Canonical skill names, in file order.
extern const char* const kSkillNames[13];

// Returns true iff the FO3SAVEGAME magic is present at offset 0 of data.
// Returns false when data is null or size is smaller than the magic.
bool hasRawMagic(const uint8_t* data, size_t size);

// One parsed inventory record. recordOffset is the absolute offset of
// the record's leading delimiter byte in the save buffer; the quantity
// lives at recordOffset + 5. conditionOffset is the absolute offset of
// the condition float32 and is valid only when hasCondition is true.
// A qty of -1 is the non-stackable sentinel: the record carries no
// quantity field and setItemQty() refuses to write it.
struct InvItem {
    uint32_t fid;
    int32_t qty;
    bool hasCondition;
    float condition;
    size_t recordOffset;
    size_t conditionOffset;
};

// Returns the display name for a FormID from the embedded item
// database (Fallout: New Vegas entries), or nullptr when the FormID is
// unknown.
const char* itemName(uint32_t fid);

// Editor for one loaded raw save image.
//
// Semantics:
// - load() scans the offsets per the C# OffsetsClass and decodes all
//   fields below. On any failure it returns false, sets err to a human
//   readable reason, and leaves the object unusable: callers must not
//   call applyEdits() or rely on bytes() after a failed load().
// - applyEdits() writes the current field values back into the internal
//   byte buffer at the scanned offsets. The write set is the same set
//   the C# save_file() writes: name, location, karma text, playtime,
//   level, S.P.E.C.I.A.L., skills, and the float stats below.
// - bytes() returns the (possibly edited) full file image. Its size is
//   always the same as the size of the input passed to load().
struct SaveEditor {
    bool load(const std::vector<uint8_t>& bytes, std::string& err);
    const std::vector<uint8_t>& bytes() const;

    std::string name;
    std::string location;
    std::string karma;
    std::string playtime;
    int level;
    int special[7];
    float skills[13];
    float xp;
    float carryWeight;
    float health;
    float actionPoints;
    float damageResist;
    float radResist;
    float karmaValue;
    float crit;
    float speed;
    float reload;
    float throwDist;
    float playerSize;
    float h2o;
    float sleep;
    float damageTol;

    void applyEdits();

    // Inventory parsed during load(). Inventory parsing is soft: when
    // it fails, load() still succeeds for the stat fields,
    // inventoryOk() returns false, inventoryError() explains why, and
    // inventory() is empty.
    const std::vector<InvItem>& inventory() const;
    bool inventoryOk() const;
    std::string inventoryError() const;

    // True when any SPECIAL value read at load was greater than 10.
    // The C# disables SPECIAL editing in that case, so applyEdits()
    // skips the SPECIAL write while this is set.
    bool specialLocked() const;

    // Writes a 4-byte LE int32 quantity at the record's offset + 5 in
    // the internal buffer, immediately, and updates the cached qty.
    // No-op for an out-of-range index or a record whose parsed qty is
    // the -1 sentinel.
    void setItemQty(size_t index, int32_t qty);

    // Writes an LE float32 at the record's condition offset in the
    // internal buffer, immediately, and updates the cached condition.
    // No-op for an out-of-range index or a record with no condition.
    void setItemCondition(size_t index, float value);

   private:
    std::vector<uint8_t> bytes_;
    // Scanned field offsets recorded by load(), used by applyEdits()
    // to write values back into bytes_. All are absolute byte offsets
    // into bytes_; -1 means not scanned.
    int offSpecial = -1;
    int offSkills[13] = {};
    int offXp = -1;
    int offCarryWeight = -1;
    int offHealth = -1;
    int offActionPoints = -1;
    int offDamageResist = -1;
    int offRadResist = -1;
    int offKarmaValue = -1;
    int offCrit = -1;
    int offSpeed = -1;
    int offReload = -1;
    int offThrowDist = -1;
    int offPlayerSize = -1;
    int offH2o = -1;
    int offSleep = -1;
    int offDamageTol = -1;
    bool loaded_ = false;
    bool specialLocked_ = false;
    std::vector<InvItem> inventory_;
    bool inventoryOk_ = false;
    std::string inventoryError_;
};

}  // namespace fnv
