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
// quantity field and setItemQty() refuses to write it. sid is the
// record's index into the FormID table (the 3-byte big-endian value at
// recordOffset + 1) and recordLength is the record's full byte length.
struct InvItem {
    uint32_t fid;
    int32_t sid;
    int32_t qty;
    bool hasCondition;
    float condition;
    size_t recordOffset;
    size_t recordLength;
    size_t conditionOffset;
};

// One item the insertion flow (insertItem) may add to the loaded save:
// a simple consumable whose FormID is already registered in the save's
// FormID table at index sid, and which is not already in the inventory.
struct InsertableItem {
    uint32_t fid;
    int32_t sid;
    std::string name;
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
// - bytes() returns the (possibly edited) full file image. Its size
//   is the size of the input passed to load(), except after a
//   successful insertItem(), which grows it by the inserted record.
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

    // Load order plugin names in file order (FalloutNV.esm first), as
    // scanned by load(). Empty when the load-order section was absent.
    const std::vector<std::string>& loadOrder() const;

    // The FormID table scanned by load(), with the C# off-by-one kept:
    // index 0 is the identifier count word itself, and item SIDs index
    // this table as-is.
    const std::vector<uint32_t>& formidTable() const;

    // Absolute offset of the File Location Table (the walked position
    // whose first word is the FormID array offset), or 0 when load()
    // has not run.
    size_t fltOffset() const;

    // Inventory slice anchors scanned by load(): the item records are
    // bytes_[inventoryFirstItem(), inventoryEndItem()). Both are 0
    // when the inventory did not parse.
    size_t inventoryFirstItem() const;
    size_t inventoryEndItem() const;

    // Items that insertItem() may add to this save right now, sorted
    // by name. Eligibility is re-derived from the loaded bytes on
    // every call: database type exactly ALCH (with the load-order DLC
    // prefix remap applied), the remapped FormID already registered in
    // this save's FormID table (no table entries are ever added), SID
    // above 0 with no 0x7C byte in its 3-byte big-endian form, not
    // already in the inventory, name resolves, and a usable template
    // record exists in the inventory. Empty when nothing is eligible;
    // insertableItemsNote() then explains why.
    std::vector<InsertableItem> insertableItems() const;

    // Human readable reason the insertable list is empty (no usable
    // template record, inventory unreadable, or no eligible items).
    // Empty string when the list is not empty.
    std::string insertableItemsNote() const;

    // True item insertion, mirroring the web editor's insertItem: one
    // new record for fid is cloned from the inventory's template
    // record and spliced at the end of the inventory, and the stored
    // offsets that point past it (File Location Table formIDArray,
    // history and globalData2, plus the player change form's stored
    // data length) grow by the record length. The mutated bytes pass
    // the full verification gate (size delta, byte-diff discipline,
    // ledger read-back, structural re-walk, full re-parse comparison)
    // before anything is committed; on any failure this returns false,
    // sets err, and the editor is left exactly as it was. On success
    // the editor holds the grown save (bytes() is 11 bytes longer)
    // with all state re-scanned, so inventory() shows the new item
    // last. Note: insertion operates on bytes(); pending field edits
    // must be flushed with applyEdits() first, the same contract the
    // web flow uses when it materializes edits onto a scratch save.
    bool insertItem(uint32_t fid, std::string& err);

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
    // Structural state scanned by load() and consumed by the
    // insertion flow: load order names, the FormID table (index 0 is
    // the count word), the File Location Table offset, and the
    // inventory slice anchors. invFirstItem/invEndItem are -1 when
    // the inventory did not parse.
    std::vector<std::string> loadOrder_;
    std::vector<uint32_t> formidTable_;
    int fltOffset_ = -1;
    int invFirstItem_ = -1;
    int invEndItem_ = -1;
};

}  // namespace fnv
